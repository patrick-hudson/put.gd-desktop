#include "fixtures/U2Fixtures.h"
#include "app/ErrorLog.h"
#include "app/LocalServer.h"
#include "app/RecordingHelperBackend.h"
#include "app/ScrollHelperBackend.h"
#include "putgd/strings/resident.h"
#include "fixtures/FakeRecordingBackend.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include "fixtures/Waits.h"
using namespace putgd;using namespace putgd::test;

namespace {
struct Call {Error error;QJsonObject result;bool done=false;};
Call call(LocalServer& server,const QString& method,const QJsonObject& params){
 Call outcome;server.dispatch({{"schemaVersion",1},{"requestId",method},{"session",server.socketPath()},{"method",method},{"params",params}},[&](Error e,QJsonObject r){outcome={e,r,true};});
 (void)putgd::test::waitFor([&]{return outcome.done;});
 return outcome;
}
QJsonObject region(){return {{"kind","region"},{"rect",QJsonArray{100,100,1280,720}}};}
struct Harness {
 QTemporaryDir dir;ProviderRegistry registry;std::shared_ptr<OpaqueProvider> provider=std::make_shared<OpaqueProvider>();SettingsService settings;Source source;std::unique_ptr<OperationService> operations;std::unique_ptr<HistoryService> history;std::unique_ptr<LocalServer> server;FakeRecordingBackend* backend=nullptr;
 explicit Harness(bool local=true):settings(dir.filePath("config.json"),[this](auto id,auto value){return registry.validate(id,value);}){
  registry.add("opaque",provider);
  auto doc=configuration(dir.path(),local);if(!local){auto archive=doc["archive"].toObject();archive["keepUploads"]=true;doc["archive"]=archive;}
  if(!settings.save(doc,{}))qFatal("configuration rejected");
  open();
 }
 void open(){operations=std::make_unique<OperationService>(dir.filePath("data"),settings,registry,source);auto fake=std::make_unique<FakeRecordingBackend>();backend=fake.get();operations->setRecordingBackend(std::move(fake));history=std::make_unique<HistoryService>(*operations);server=std::make_unique<LocalServer>(settings,*operations,*history);}
 Call rec(const QString& command,const QJsonObject& params={}){return call(*server,"recording."+command,params);}
 QString state(const QString& id){return rec("inspect",{{"id",id}}).result["state"].toString();}
 QString prepareReady(const QJsonObject& extra={}){
  QJsonObject params{{"target",region()},{"format","mp4"}};for(auto it=extra.begin();it!=extra.end();++it)params[it.key()]=it.value();
  const auto prepared=rec("prepare",params);if(prepared.error)return {};
  const auto id=prepared.result["recordingId"].toString();
  (void)putgd::test::waitFor([&]{return rec("inspect",{{"id",id}}).result["state"]=="ready";},3000);
  return id;
 }
};
}

// Recordings upload to the test destination, with its Encrypted links setting and label as given.
void uploadRecordings(Harness& h,const QJsonObject& encrypt,const QString& label={}){
 auto doc=h.settings.snapshot().document;auto actions=doc["actions"].toObject();auto route=actions["region"].toObject();route["shortcut"]="";actions["record"]=route;doc["actions"]=actions;
 auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();if(!encrypt.isEmpty())profile["encrypt"]=encrypt;if(!label.isEmpty())profile["label"]=label;profiles[0]=profile;doc["profiles"]=profiles;
 if(!h.settings.save(doc,h.settings.revision()))qFatal("configuration rejected");
}
// The test destination can encrypt and passed its check, with this build's putgd-cli doing it.
void encryptable(Harness& h){
 h.provider->encryptable=true;h.operations->setEncryptHelperForTesting(QStringLiteral(PUTGD_CLI_PATH));
 h.operations->setEncryptHooks([](const QString&,const QJsonObject&){return QJsonObject{{"state","passed"}};},[](const QString&,const QJsonObject&){return QString();});
}
// A recording stopped and in review at revision 1.
QString reviewing(Harness& h){
 const auto id=h.prepareReady();if(id.isEmpty()||h.rec("start",{{"id",id}}).error)return {};
 return h.rec("stop",{{"id",id}}).result["state"]=="reviewing"?id:QString();
}
// The recording's operation once its upload has finished (recording.upload answers when the export starts).
// False when it hasn't finished in time; callers QVERIFY it.
bool settled(Harness& h,const QString& id,Operation& op){
 HistoryStore journal(h.operations->databasePath());
 const bool done=putgd::test::waitFor([&]{const auto now=journal.operation(id);return QStringList{"completed","partial","failed","cancelled"}.contains(now.stateName())&&!now.items.isEmpty()&&h.operations->diagnostics()["activeOperations"].toInt()==0;},20000);
 op=journal.operation(id);return done;
}
// The window's own Upload or Try again, as its buttons send them: no encrypt of their own.
void windowUpload(Harness& h,const QString& id,const char* event="uploadRequested"){h.backend->sink({{"id",id},{"event",event},{"revision",1}});}
// The window's Upload was refused before any export: the window is raised with the reason
// (containing `reason`), and offers no Try again, since there is no failed export to retry.
bool refusedBeforeExport(Harness& h,const QString& id,const QString& reason){
 if(!putgd::test::waitFor([&]{return h.backend->log.contains("raise");}))return false;
 const auto raised=h.backend->lastControlParams;
 return raised["error"].toString().contains(reason)&&!raised["retry"].toBool(true)&&h.backend->exports==0&&h.provider->uploads.load()==0&&h.state(id)=="reviewing";
}
// No review command set the window's Encrypt toggle.
bool noToggleCommands(const Harness& h){for(const auto& call:h.backend->reviewCalls)if(call["action"]=="encrypt")return false;return true;}
class RecordingServiceContract:public QObject {
 Q_OBJECT
private slots:
 void incompatibleWindowListDoesNotOpenPortal(){
  struct Windows final:RecordingWindows {
   Error windowListError()const override{return {"helper_incompatible","unsupported protocol",{}};}
   void listWindows(Reply reply)override{reply(windowListError(),{});}
  } windows;
  Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
  h.operations->recording().setWindows(&windows);
  const auto caps=h.rec("capabilities").result;
  QVERIFY(!caps["windowList"].toBool());
  QCOMPARE(caps["windowListError"].toObject(),windows.windowListError().toJson());
  QCOMPARE(h.rec("windows").error.code,QString("helper_incompatible"));
  const auto prepared=h.rec("prepare",{{"target",QJsonObject{{"kind","window"}}},{"format","mp4"}});
  QVERIFY2(!prepared.error,qPrintable(prepared.error.code));
  const auto id=prepared.result["recordingId"].toString();
  HistoryStore journal(h.operations->databasePath());
  PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("failed"));
  QCOMPARE(journal.operation(id).error.code,QString("helper_incompatible"));
  QVERIFY(!h.backend->log.contains("prepare"));
 }
 void reviewDestinationUsesTheAcceptedSnapshot_data(){
  QTest::addColumn<QString>("mode");
  for(const auto* mode:{"private","local"})QTest::newRow(mode)<<QString(mode);
 }
 void reviewDestinationUsesTheAcceptedSnapshot(){
  QFETCH(QString,mode);Harness h(mode=="local");PUTGD_TRY_VERIFY(h.operations->ready());
  if(mode!="local"){
   auto doc=h.settings.snapshot().document;auto actions=doc["actions"].toObject();auto route=actions["region"].toObject();route["publicationMode"]=mode;route["shortcut"]="";actions["record"]=route;doc["actions"]=actions;
   QVERIFY(h.settings.save(doc,h.settings.revision()));
  }
  h.backend->deferPrepare=true;
  const auto prepared=h.rec("prepare",{{"target",region()},{"format","mp4"}});QVERIFY(!prepared.error);
  PUTGD_TRY_VERIFY(bool(h.backend->pendingPrepare));
  const auto snapshot=h.backend->lastReviewOptions;
  QCOMPARE(snapshot["sharingMode"].toString(),mode=="default"?QString("share"):mode);
  if(mode=="local")QCOMPARE(snapshot["summary"].toString(),QString("Save to the local archive"));
  else {
   QCOMPARE(snapshot["destination"].toString(),QString("Synthetic opaque provider"));
   QVERIFY(snapshot["summary"].toString().contains(mode=="private"?"Private upload to":"Shared link"));
   auto doc=h.settings.snapshot().document;auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();profile["label"]="Changed after acceptance";profiles[0]=profile;doc["profiles"]=profiles;QVERIFY(h.settings.save(doc,h.settings.revision()));
  }
  auto ready=std::move(h.backend->pendingPrepare);ready({},{});
  const auto id=prepared.result["recordingId"].toString();PUTGD_TRY_COMPARE(h.state(id),QString("ready"));
  QCOMPARE(h.backend->lastReviewOptions,snapshot);
  QVERIFY(!h.rec("cancel",{{"id",id}}).error);
 }
 // #3085: the review knows the GIF and WebP limits when it opens, not only once an edit is answered.
 void theReviewGetsTheAnimationLimitsFromTheStart(){
  Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
  auto doc=h.settings.snapshot().document;auto limits=doc["limits"].toObject();limits["recordingAnimationSeconds"]=4;limits["recordingAnimationEdge"]=640;doc["limits"]=limits;
  QVERIFY(h.settings.save(doc,h.settings.revision()));
  const auto prepared=h.rec("prepare",{{"target",region()},{"format","mp4"}});QVERIFY(!prepared.error);
  PUTGD_TRY_VERIFY(h.backend->log.contains("prepare"));
  QCOMPARE(h.backend->lastReviewOptions["limits"].toObject(),(QJsonObject{{"animationSeconds",4},{"animationEdge",640}}));
  QVERIFY(!h.rec("cancel",{{"id",prepared.result["recordingId"].toString()}}).error);
 }
 void lifecycleAdmitsOnlyTheExplicitUploadExport(){
  Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
  const auto prepared=h.rec("prepare",{{"target",region()},{"format","mp4"},{"audio",QJsonObject{{"system",true}}},{"fps",24}});
  QVERIFY2(!prepared.error,qPrintable(prepared.error.message));const auto id=prepared.result["recordingId"].toString();QVERIFY(!id.isEmpty());QCOMPARE(prepared.result["operationId"].toString(),id);
  QCOMPARE(prepared.result["state"].toString(),QString("preparing"));
  PUTGD_TRY_COMPARE(h.rec("inspect",{{"id",id}}).result["state"].toString(),QString("ready"));
  QCOMPARE(h.rec("inspect",{{"id",id}}).result["canvas"].toArray(),QJsonArray({1280,720}));
  QCOMPARE(h.rec("capabilities").result["active"].toString(),id);
  // Durable intent exists before any capture; its journal state is `recording`.
  {HistoryStore journal(h.operations->databasePath());const auto op=journal.operation(id);QCOMPARE(op.stateName(),QString("recording"));QCOMPARE(op.action,QString("record"));}
  QCOMPARE(h.rec("prepare",{{"target",region()},{"format","mp4"}}).error.code,QString("recording_active"));
  QCOMPARE(h.rec("upload",{{"id",id},{"revision",1}}).error.code,QString("recording_state"));
  QCOMPARE(h.rec("pause",{{"id",id}}).error.code,QString("recording_state"));
  QCOMPARE(h.rec("start",{{"id",id}}).result["state"].toString(),QString("recording"));
  QCOMPARE(h.rec("start",{{"id",id}}).error.code,QString("recording_state"));
  QCOMPARE(h.rec("pause",{{"id",id}}).result["state"].toString(),QString("paused"));
  QCOMPARE(h.rec("resume",{{"id",id}}).result["state"].toString(),QString("recording"));
  QCOMPARE(h.rec("overlay",{{"id",id},{"visible",false}}).result["state"].toString(),QString("recording"));
  QCOMPARE(h.rec("pause",{{"id",id}}).result["state"].toString(),QString("paused"));
  // Stop while paused goes straight to private review.
  const auto stopped=h.rec("stop",{{"id",id}});QVERIFY(!stopped.error);QCOMPARE(stopped.result["state"].toString(),QString("reviewing"));QCOMPARE(stopped.result["durationUs"].toDouble(),12000000.0);QCOMPARE(stopped.result["edit"].toObject()["revision"].toDouble(),1.0);
  QCOMPARE(stopped.result["stopReason"].toString(),QString("user"));QCOMPARE(h.rec("inspect",{{"id",id}}).result,stopped.result);
  QCOMPARE(h.backend->exports,0);
  const auto preview=h.rec("preview",{{"id",id},{"time",4000000},{"maxEdge",640}});QVERIFY(!preview.error);QVERIFY(preview.result["png"].isString());QVERIFY(preview.result["retained"].toBool());QCOMPARE(preview.result["outputTimeUs"].toDouble(),4000000.0);QCOMPARE(h.backend->lastPreviewTime,qint64(4000000));
  QCOMPARE(h.rec("preview",{{"id",id},{"time",12000000}}).error.code,QString("invalid_request"));
  QCOMPARE(h.rec("edit",{{"id",id},{"revision",7},{"commands",QJsonArray{QJsonObject{{"op","resetTrim"}}}}}).error.code,QString("recording_stale"));
  const auto edited=h.rec("edit",{{"id",id},{"revision",1},{"commands",QJsonArray{QJsonObject{{"op","setTrim"},{"start",2000000},{"end",8000000}},QJsonObject{{"op","addMask"},{"mask",QJsonObject{{"kind","blur"},{"rect",QJsonArray{10,10,100,50}},{"start",3000000},{"end",5000000}}}}}}});
  QVERIFY2(!edited.error,qPrintable(edited.error.message));QCOMPARE(edited.result["edit"].toObject()["revision"].toDouble(),2.0);QCOMPARE(edited.result["retainedUs"].toDouble(),6000000.0);QCOMPARE(edited.result["edit"].toObject()["masks"].toArray().size(),1);
  // A trimmed-out frame previews but is flagged as not retained.
  const auto outside=h.rec("preview",{{"id",id},{"time",1000000}});QVERIFY(!outside.error);QVERIFY(!outside.result["retained"].toBool());QVERIFY(outside.result["outputTimeUs"].isNull());
  // Local copies export without uploading and keep the review open.
  const auto copyPath=h.dir.filePath("copy.mp4");
  QCOMPARE(h.rec("saveCopy",{{"id",id},{"path",h.dir.filePath("copy.mkv")}}).error.code,QString("invalid_request"));
  const auto saved=h.rec("saveCopy",{{"id",id},{"path",copyPath}});QVERIFY2(!saved.error,qPrintable(saved.error.message));QCOMPARE(saved.result["state"].toString(),QString("exporting"));QCOMPARE(saved.result["pending"].toString(),QString("saveCopy"));
  PUTGD_TRY_COMPARE(h.state(id),QString("reviewing"));
  {const auto last=h.rec("inspect",{{"id",id}}).result["lastExport"].toObject();QCOMPARE(last["command"].toString(),QString("saveCopy"));QCOMPARE(last["status"].toString(),QString("saved"));QCOMPARE(last["path"].toString(),copyPath);
   QCOMPARE(last["revision"].toDouble(),2.0);QCOMPARE(last["bytes"].toDouble(),double(h.backend->exportBytes.size()));QCOMPARE(last["durationUs"].toDouble(),6000000.0);}
  {QFile copy(copyPath);QVERIFY(copy.open(QIODevice::ReadOnly));QCOMPARE(copy.readAll(),h.backend->exportBytes);}
  QVERIFY(h.backend->log.contains("savedCopy"));QCOMPARE(h.backend->lastControlParams["path"].toString(),copyPath);QCOMPARE(h.backend->lastControlParams["revision"].toDouble(),2.0);
  QCOMPARE(h.backend->exports,1);QCOMPARE(h.backend->lastEdit.trimStart,qint64(2000000));QCOMPARE(*h.backend->lastEdit.trimEnd,qint64(8000000));QCOMPARE(h.backend->lastEdit.masks.size(),1);QVERIFY(h.backend->lastConfig.audio.system);QCOMPARE(h.backend->lastConfig.fps,24);
  QCOMPARE(h.rec("saveCopy",{{"id",id},{"path",copyPath}}).error.code,QString("file_exists"));
  QVERIFY(!h.rec("saveCopy",{{"id",id},{"path",copyPath},{"overwrite",true}}).error);
  // Export acceptance precedes its queued completion. Check stale revisions
  // once the overwrite has actually returned the session to private review.
  PUTGD_TRY_COMPARE(h.state(id),QString("reviewing"));
  QCOMPARE(h.rec("inspect",{{"id",id}}).result["lastExport"].toObject()["status"].toString(),QString("saved"));
  {HistoryStore journal(h.operations->databasePath());QCOMPARE(journal.operation(id).stateName(),QString("recording"));QCOMPARE(journal.operation(id).items.size(),0);}
  // Only Upload at the reviewed revision admits bytes.
  QCOMPARE(h.rec("upload",{{"id",id},{"revision",1}}).error.code,QString("recording_stale"));
  const auto uploaded=h.rec("upload",{{"id",id},{"revision",2}});QVERIFY2(!uploaded.error,qPrintable(uploaded.error.message));QCOMPARE(uploaded.result["state"].toString(),QString("exporting"));QCOMPARE(uploaded.result["pending"].toString(),QString("upload"));QCOMPARE(uploaded.result["operationId"].toString(),id);
  PUTGD_TRY_COMPARE(h.backend->discards,1);QCOMPARE(h.backend->exports,3);
  QCOMPARE(h.rec("inspect",{{"id",id}}).error.code,QString("recording_unavailable"));
  HistoryStore journal(h.operations->databasePath());PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("completed"));PUTGD_TRY_COMPARE(h.operations->diagnostics()["activeOperations"].toInt(),0);
  const auto op=journal.operation(id);QCOMPARE(op.items.size(),1);const auto item=op.items.first();
  QCOMPARE(item.artifact.mime,QString("video/mp4"));QCOMPARE(item.artifact.category,QString("videos"));QVERIFY(!item.artifact.originalFile);QVERIFY2(item.artifact.name.startsWith("Screen-Recording-")&&item.artifact.name.endsWith(".mp4"),qPrintable(item.artifact.name));
  QCOMPARE(item.uploadStatus,QString("local_only"));QCOMPARE(item.local.status,QString("saved"));
  {QFile archived(item.local.path);QVERIFY(archived.open(QIODevice::ReadOnly));QCOMPARE(archived.readAll(),h.backend->exportBytes);}
  ArtifactStore artifacts(h.dir.filePath("data/artifacts"));QVERIFY(!artifacts.verify(item.artifact));
  PUTGD_TRY_VERIFY(!QDir(h.backend->staging).exists());
  QCOMPARE(h.provider->uploads.load(),0);QCOMPARE(h.source.reads,0);
  QVERIFY(h.rec("capabilities").result["active"].isNull());
 }
 // #1613: preview reports a cut as not kept and maps output time through the cuts.
 void cancelAndFailureNeverAdmitBytes(){
  Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
  auto id=h.prepareReady();QVERIFY(!id.isEmpty());
  QCOMPARE(h.rec("start",{{"id",id}}).result["state"].toString(),QString("recording"));
  const auto cancelled=h.rec("cancel",{{"id",id}});QVERIFY(!cancelled.error);QCOMPARE(cancelled.result["state"].toString(),QString("cancelled"));
  QCOMPARE(h.backend->cancels,1);QCOMPARE(h.backend->discards,1);QCOMPARE(h.backend->exports,0);
  HistoryStore journal(h.operations->databasePath());PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("cancelled"));QVERIFY(journal.operation(id).cancelled);QVERIFY(journal.operation(id).items.isEmpty());
  PUTGD_TRY_VERIFY(!QDir(h.backend->staging).exists());PUTGD_TRY_COMPARE(h.operations->diagnostics()["activeOperations"].toInt(),0);
  QCOMPARE(h.rec("cancel",{{"id",id}}).error.code,QString("recording_unavailable"));
  // A backend failure at start fails the operation; nothing is retried or uploaded.
  h.backend->failStart=true;id=h.prepareReady();QVERIFY(!id.isEmpty());
  QCOMPARE(h.rec("start",{{"id",id}}).error.code,QString("recording_start_failed"));
  PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("failed"));QCOMPARE(journal.operation(id).error.code,QString("recording_start_failed"));PUTGD_TRY_COMPARE(h.operations->diagnostics()["activeOperations"].toInt(),0);
  // An export failure keeps the review open and the original unpublished.
  h.backend->failStart=false;h.backend->failExport=true;id=h.prepareReady();QVERIFY(!id.isEmpty());
  QVERIFY(!h.rec("start",{{"id",id}}).error);QCOMPARE(h.rec("stop",{{"id",id}}).result["state"].toString(),QString("reviewing"));
  QVERIFY(!h.rec("upload",{{"id",id},{"revision",1}}).error);
  PUTGD_TRY_COMPARE(h.state(id),QString("reviewing"));
  {const auto last=h.rec("inspect",{{"id",id}}).result["lastExport"].toObject();QCOMPARE(last["command"].toString(),QString("upload"));QCOMPARE(last["status"].toString(),QString("failed"));QCOMPARE(last["error"].toObject()["code"].toString(),QString("recording_export_failed"));}QCOMPARE(journal.operation(id).stateName(),QString("recording"));QVERIFY(journal.operation(id).items.isEmpty());
  h.backend->failExport=false;QVERIFY(!h.rec("upload",{{"id",id},{"revision",1}}).error);PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("completed"));
  QCOMPARE(h.provider->uploads.load(),0);
 }
 void diskFinalizationFailureDoesNotClaimReviewOrUpload(){
  Harness h;PUTGD_TRY_VERIFY(h.operations->ready());const auto id=h.prepareReady();QVERIFY(!id.isEmpty());QVERIFY(!h.rec("start",{{"id",id}}).error);
  const Error failure{"recording_disk_full","Couldn't finish saving the recording.",{{"reason","disk_space"},{"freeBytes",0},{"finalized",false}}};
  h.backend->sink({{"id",id},{"event","failed"},{"error",failure.toJson()}});
  HistoryStore journal(h.operations->databasePath());PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("failed"));
  QCOMPARE(journal.operation(id).error.code,failure.code);
  for(auto it=failure.details.begin();it!=failure.details.end();++it)QCOMPARE(journal.operation(id).error.details[it.key()],it.value());
  QCOMPARE(h.rec("inspect",{{"id",id}}).error.code,QString("recording_unavailable"));QVERIFY(journal.operation(id).items.isEmpty());QCOMPARE(h.backend->exports,0);QCOMPARE(h.provider->uploads.load(),0);
 }
 // U1: every review-window proposal is answered by its number; a refused one
 // carries its code, message and the revision it was proposed at, and a
 // recording.review action whose own proposal was refused returns that refusal.
 // U3/U19/U27: recording.review retryExport asks the window's Try again guard
 // first (its refusal, or a window that can't be asked, is the error), then
 // replies with the resident's own answer to this request: the export-start
 // state, or the resident's refusal.
 // U28: an action's proposal outcomes are read when its reply arrives, so 128
 // newer proposals answered before the follow-up inspect can't make a committed
 // edit look unanswered.
 // The upload rule, checked again in the resident: an upload at a revision
 // that isn't the current one, or while an export runs, is refused with the
 // reason (the window reopens with it) and never exported.
 void anUploadOnlyExportsItsOwnRevision(){
  Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
  const auto id=h.prepareReady();QVERIFY(!id.isEmpty());QVERIFY(!h.rec("start",{{"id",id}}).error);QVERIFY(!h.rec("stop",{{"id",id}}).error);
  QVERIFY(!h.rec("edit",{{"id",id},{"revision",1},{"commands",QJsonArray{QJsonObject{{"op","addCut"},{"start",2000000},{"end",3000000}}}}}).error);
  h.backend->log.clear();
  h.backend->sink({{"id",id},{"event","uploadRequested"},{"revision",1}});
  PUTGD_TRY_VERIFY(h.backend->log.contains("raise"));
  QVERIFY(h.backend->lastControlParams["error"].toString().contains("the upload didn't start"));
  QVERIFY(!h.backend->lastControlParams["retry"].toBool(true));  // U35: no Try again
  QCOMPARE(h.backend->exports,0);QCOMPARE(h.state(id),QString("reviewing"));
  // During an export (a copy being saved), an upload is refused out loud.
  h.backend->deferExports=true;
  QVERIFY(!h.rec("saveCopy",{{"id",id},{"path",h.dir.filePath("copy.mp4")}}).error);
  QCOMPARE(h.state(id),QString("exporting"));
  h.backend->log.clear();
  h.backend->sink({{"id",id},{"event","uploadRequested"},{"revision",2}});
  PUTGD_TRY_VERIFY(h.backend->log.contains("raise"));
  QVERIFY(h.backend->lastControlParams["error"].toString().contains("Another export is running"));
  QVERIFY(!h.backend->lastControlParams["retry"].toBool(true));
  // U34: a proposal answered during the export reaches the window once review resumes.
  const auto before=h.backend->answers.size();
  h.backend->sink({{"id",id},{"event","edit"},{"revision",2},{"proposal",7},{"commands",QJsonArray{QJsonObject{{"op","resetTrim"}}}}});
  PUTGD_COMPARE_STEADY(h.backend->answers.size(),before,200);
  QCOMPARE(h.backend->exports,1);
  h.backend->pendingExports.takeFirst()();
  PUTGD_TRY_COMPARE(h.state(id),QString("reviewing"));
  QCOMPARE(h.backend->exports,1);
  PUTGD_TRY_COMPARE(h.backend->answers.size(),before+1);
  QCOMPARE(h.backend->answers.last()["proposal"].toDouble(),7.0);
  QCOMPARE(h.backend->answers.last()["refused"].toObject()["code"].toString(),QString("recording_state"));
 }
 // U31: Try again after a failed Upload retries that Upload's revision; once
 // the edit changed it is refused (press Upload), never uploaded at the new one.
 // U32: the upload carries the output the window shows; any other is refused.
 // Pushes name the window's latest output choice the resident applied.
 void anUploadMustCarryTheShownOutput(){
  Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
  const auto id=h.prepareReady();QVERIFY(!id.isEmpty());QVERIFY(!h.rec("start",{{"id",id}}).error);QVERIFY(!h.rec("stop",{{"id",id}}).error);
  h.backend->sink({{"id",id},{"event","configChanged"},{"seq",3},{"config",QJsonObject{{"format","webm"},{"codec","vp9"}}}});
  PUTGD_TRY_COMPARE(h.rec("inspect",{{"id",id}}).result["config"].toObject()["format"].toString(),QString("webm"));
  h.backend->sink({{"id",id},{"event","edit"},{"revision",1},{"proposal",1},{"commands",QJsonArray{QJsonObject{{"op","addCut"},{"start",2000000},{"end",3000000}}}}});
  PUTGD_TRY_COMPARE(h.backend->answers.size(),1);
  QCOMPARE(h.backend->lastPush["configSeq"].toDouble(),3.0);
  h.backend->log.clear();
  auto mp4=h.rec("inspect",{{"id",id}}).result["config"].toObject();mp4["format"]="mp4";mp4["codec"]="h264";
  h.backend->sink({{"id",id},{"event","uploadRequested"},{"revision",2},{"config",mp4}});
  PUTGD_TRY_VERIFY(h.backend->log.contains("raise"));
  QVERIFY(h.backend->lastControlParams["error"].toString().contains("ormat or audio changed"));QVERIFY(!h.backend->lastControlParams["retry"].toBool(true));
  QCOMPARE(h.backend->exports,0);
  h.backend->sink({{"id",id},{"event","uploadRequested"},{"revision",2},{"config",h.rec("inspect",{{"id",id}}).result["config"]}});
  PUTGD_TRY_COMPARE(h.backend->exports,1);
 }
 // D16: the review's Format menu can leave captured sound out of the export,
 // but never adds a source that wasn't captured.
 void reviewAudioChoiceNeverExceedsTheCapture(){
  Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
  h.backend->stopAudioSources={{"system",true},{"microphone",true}};
  const auto id=h.prepareReady({{"audio",QJsonObject{{"system",true}}}});QVERIFY(!id.isEmpty());QVERIFY(!h.rec("start",{{"id",id}}).error);QVERIFY(!h.rec("stop",{{"id",id}}).error);
  const auto audio=[&]{return h.rec("inspect",{{"id",id}}).result["config"].toObject()["audio"].toObject();};
  QVERIFY(audio()["system"].toBool()&&audio()["microphone"].toBool());
  const auto choose=[&](bool system,bool microphone){h.backend->sink({{"id",id},{"event","configChanged"},{"config",QJsonObject{{"format","mp4"},{"codec","h264"},{"audio",QJsonObject{{"system",system},{"microphone",microphone}}}}}});};
  choose(false,false);
  PUTGD_TRY_VERIFY(!audio()["system"].toBool()&&!audio()["microphone"].toBool());
  QVERIFY(!h.rec("upload",{{"id",id},{"revision",1}}).error);
  PUTGD_TRY_COMPARE(h.backend->exports,1);
  QVERIFY(!h.backend->lastConfig.audio.system);QVERIFY(!h.backend->lastConfig.audio.microphone);
 }
 // U42: a format choice made while an export runs is applied when review
 // resumes, and the next push names it, so window and resident agree.
 // U43: past the export's deadline the helper still exports and takes no edit:
 // answers wait until its late result, not until the resident's timeout.
 // V2: past an export's deadline the helper still exports: a second Upload or
 // Save a copy is refused (recording_state) until its late result, so nothing is
 // sent to the busy helper and the held answers stay held.
 // D32: Try again exports exactly the output of the failed press; once the
 // output changed it is refused (press Upload again), never exported with either.
 // #2079: recording.upload's encrypt decides that upload alone. The review's Encrypt toggle is never
 // driven by it: no review command is sent, and an upload started later from the window still
 // follows the toggle as the user set it.
 void uploadRequestsEncryptWithoutTouchingTheToggle_data(){
  QTest::addColumn<bool>("toggle");QTest::addColumn<bool>("request");
  QTest::newRow("encrypt with the toggle off")<<false<<true;QTest::newRow("plain with the toggle on")<<true<<false;
 }
 void uploadRequestsEncryptWithoutTouchingTheToggle(){
  QFETCH(bool,toggle);QFETCH(bool,request);
  Harness h(false);uploadRecordings(h,QJsonObject{{"mode",toggle?"on":"off"}});encryptable(h);PUTGD_TRY_VERIFY(h.operations->ready());
  const auto id=reviewing(h);QVERIFY(!id.isEmpty());
  // The user set the toggle (the window's encrypt event, as a click sends).
  h.backend->sink({{"id",id},{"event","encrypt"},{"on",toggle}});
  const auto uploaded=h.rec("upload",{{"id",id},{"revision",1},{"encrypt",request}});QVERIFY2(!uploaded.error,qPrintable(uploaded.error.message));
  QVERIFY(noToggleCommands(h));
  Operation op;QVERIFY(settled(h,id,op));QCOMPARE(op.stateName(),QString("completed"));
  const auto item=op.items.value(0);QCOMPARE(item.uploadStatus,QString("uploaded"));QCOMPARE(item.encrypted(),request);QCOMPARE(h.provider->uploads.load(),1);
 }
 // Asked for where it can't happen, or at a stale revision, it is refused before anything is
 // exported or sent, and it leaves the toggle as it was: a later upload from the window follows it.
 void refusedEncryptRequestsChangeNothing_data(){
  QTest::addColumn<bool>("canEncrypt");QTest::addColumn<int>("revision");QTest::addColumn<QString>("code");QTest::addColumn<bool>("checked");
  QTest::newRow("destination can't encrypt")<<false<<1<<"encrypt_unavailable"<<true;QTest::newRow("stale revision")<<true<<7<<"recording_stale"<<true;
  // #2118: only the encrypted-page check missing is said as on every other path.
  QTest::newRow("destination not checked")<<true<<1<<"encrypt_check_required"<<false;
 }
 void refusedEncryptRequestsChangeNothing(){
  QFETCH(bool,canEncrypt);QFETCH(int,revision);QFETCH(QString,code);QFETCH(bool,checked);
  Harness h(false);uploadRecordings(h,QJsonObject{{"mode","off"}});if(canEncrypt)encryptable(h);
  if(!checked)h.operations->setEncryptHooks([](const QString&,const QJsonObject&){return QJsonObject{{"state","untested"}};},[](const QString&,const QJsonObject&){return QString();});
  PUTGD_TRY_VERIFY(h.operations->ready());
  const auto id=reviewing(h);QVERIFY(!id.isEmpty());
  QCOMPARE(h.rec("upload",{{"id",id},{"revision",revision},{"encrypt",true}}).error.code,code);
  QCOMPARE(h.backend->exports,0);QCOMPARE(h.state(id),QString("reviewing"));QVERIFY(noToggleCommands(h));
  // The window's own Upload (no encrypt) follows the toggle, still off: a plain upload.
  QVERIFY2(!h.rec("upload",{{"id",id},{"revision",1}}).error,"plain upload");
  Operation op;QVERIFY(settled(h,id,op));QCOMPARE(op.stateName(),QString("completed"));
  const auto item=op.items.value(0);QCOMPARE(item.uploadStatus,QString("uploaded"));QVERIFY(!item.encrypted());QCOMPARE(h.provider->uploads.load(),1);
 }
 // Encrypt on but unavailable (the destination type can't encrypt), a refused plain request, then the
 // window's Upload: it still asks for encryption, as the window shows, so nothing goes out in plaintext.
 // A toggle change the window sends while an export runs is kept: the export in flight keeps the
 // choice it was admitted with, and the window's next Upload uses the toggle as the window shows it.
 // encrypt true with a saved passphrase that isn't loaded is refused before the export, as the upload
 // would refuse it after; nothing is exported.
 void encryptRequestWithALockedPassphraseExportsNothing(){
  Harness h(false);uploadRecordings(h,QJsonObject{{"mode","passphrase"},{"passphraseCredentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}});encryptable(h);PUTGD_TRY_VERIFY(h.operations->ready());
  const auto id=reviewing(h);QVERIFY(!id.isEmpty());
  QCOMPARE(h.rec("upload",{{"id",id},{"revision",1},{"encrypt",true}}).error.code,QString("encrypt_passphrase_locked"));
  QCOMPARE(h.backend->exports,0);QCOMPARE(h.state(id),QString("reviewing"));
  // The window's Upload, with the toggle on (the destination's setting), is refused the same way.
  windowUpload(h,id);QVERIFY(refusedBeforeExport(h,id,"passphrase isn't loaded"));
  QVERIFY(!h.rec("cancel",{{"id",id}}).error);
 }
 // The export in flight keeps the choice it was admitted with: Encrypt turned on during a plain
 // upload's export doesn't encrypt that upload.
 void inFlightUploadKeepsItsAdmittedChoice(){
  Harness h(false);uploadRecordings(h,QJsonObject{{"mode","off"}});encryptable(h);PUTGD_TRY_VERIFY(h.operations->ready());
  const auto id=reviewing(h);QVERIFY(!id.isEmpty());
  h.backend->deferExports=true;windowUpload(h,id);PUTGD_TRY_COMPARE(h.state(id),QString("exporting"));
  h.backend->sink({{"id",id},{"event","encrypt"},{"on",true}});
  PUTGD_TRY_COMPARE(h.backend->pendingExports.size(),1);h.backend->pendingExports.takeFirst()();
  Operation op;QVERIFY(settled(h,id,op));QCOMPARE(op.stateName(),QString("completed"));QVERIFY(!op.items.value(0).encrypted());QCOMPARE(h.provider->uploads.load(),1);
 }
 // Try again keeps the choice the failed upload was admitted with, from the toggle too: encrypted
 // by the toggle, failed, toggle turned off, Try again uploads encrypted.
 // Try again after a failed recording.upload with encrypt true uploads encrypted, the toggle off.
 void retryOfAnEncryptRequestStaysEncrypted(){
  Harness h(false);uploadRecordings(h,QJsonObject{{"mode","off"}});encryptable(h);PUTGD_TRY_VERIFY(h.operations->ready());
  const auto id=reviewing(h);QVERIFY(!id.isEmpty());
  h.backend->failExport=true;QVERIFY(!h.rec("upload",{{"id",id},{"revision",1},{"encrypt",true}}).error);
  PUTGD_TRY_COMPARE(h.rec("inspect",{{"id",id}}).result["lastExport"].toObject()["status"].toString(),QString("failed"));QCOMPARE(h.state(id),QString("reviewing"));
  h.backend->failExport=false;windowUpload(h,id,"retryExportRequested");
  Operation op;QVERIFY(settled(h,id,op));QCOMPARE(op.stateName(),QString("completed"));QVERIFY(op.items.value(0).encrypted());QCOMPARE(h.provider->uploads.load(),1);QVERIFY(noToggleCommands(h));
 }
 // The review's Encrypt toggle comes with any upload route, even to a destination called "local".
 // The recording's destination takes files up to 1 000 bytes and the export is larger. The review is told the
 // limit and the other saved destination before Upload; after the export the exact file is checked before
 // anything is sent: refused, it names the size, the limit and Roomy, and keeps the export; Upload to Roomy
 // then sends that export (no second one), and the operation, its route and History move there.
 // Sol A27 (security): an encrypted recording on an image host that needs a passphrase follows its Other uploads link
 // only with that rule. The link encrypts with a key only, so recording.upload is refused before any export.
 void encryptedRecordingFollowingTheLinkKeepsThePassphraseRule(){
  Harness h(false);encryptable(h);PUTGD_TRY_VERIFY(h.operations->ready());
  auto host=std::make_shared<OpaqueProvider>();host->acceptedTypes={"png","gif"};h.registry.add("imghost",host);
  auto doc=h.settings.snapshot().document;auto profiles=doc["profiles"].toArray();
  auto files=profiles[0].toObject();files["encrypt"]=QJsonObject{{"mode","on"}};profiles[0]=files;
  auto pics=files;pics["id"]="pics";pics["label"]="Pics";pics["provider"]="imghost";pics["otherUploads"]="test";
  pics["encrypt"]=QJsonObject{{"mode","passphrase"},{"passphraseCredentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
  profiles.append(pics);doc["profiles"]=profiles;
  auto actions=doc["actions"].toObject();auto route=actions["region"].toObject();route["shortcut"]="";route["destination"]="upload";route["profileId"]="pics";actions["record"]=route;doc["actions"]=actions;
  QVERIFY(h.settings.save(doc,h.settings.revision()));
  const auto id=reviewing(h);QVERIFY(!id.isEmpty());
  const auto refused=h.rec("upload",{{"id",id},{"revision",1},{"encrypt",true}});
  QCOMPARE(refused.error.code,QString("encrypt_passphrase_required"));
  QCOMPARE(h.backend->exports,0);QCOMPARE(h.provider->uploads.load(),0);QCOMPARE(host->uploads.load(),0);QCOMPARE(h.state(id),QString("reviewing"));
  // The review's own Upload with the destination's default Encrypt is refused the same way, with the reason shown.
  windowUpload(h,id);QVERIFY(refusedBeforeExport(h,id,QStringLiteral("encrypts with a passphrase")));
 }
 // CodeRabbit: whether the image host can encrypt is read from the destination the recording accepted, as the rest of
 // the route. A destination edited during review to one that can encrypt doesn't drop the link: the clip still goes,
 // encrypted, to the linked destination, not refused and never to the image host.
 void encryptedRecordingFollowsTheAcceptedDestinationsLink(){
  Harness h(false);encryptable(h);PUTGD_TRY_VERIFY(h.operations->ready());
  auto host=std::make_shared<OpaqueProvider>();host->acceptedTypes={"png","mp4"};h.registry.add("imghost",host);
  auto doc=h.settings.snapshot().document;auto profiles=doc["profiles"].toArray();
  auto files=profiles[0].toObject();files["encrypt"]=QJsonObject{{"mode","on"}};profiles[0]=files;
  auto pics=files;pics["id"]="pics";pics["label"]="Pics";pics["provider"]="imghost";pics["otherUploads"]="test";pics.remove("encrypt");
  profiles.append(pics);doc["profiles"]=profiles;
  auto actions=doc["actions"].toObject();auto route=actions["region"].toObject();route["shortcut"]="";route["destination"]="upload";route["profileId"]="pics";actions["record"]=route;doc["actions"]=actions;
  QVERIFY(h.settings.save(doc,h.settings.revision()));
  const auto id=reviewing(h);QVERIFY(!id.isEmpty());
  // During review, Pics becomes a destination of a type that can encrypt and takes every file.
  doc=h.settings.snapshot().document;profiles=doc["profiles"].toArray();
  for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]=="pics"){auto edited=profiles[i].toObject();edited["provider"]=profiles[0].toObject()["provider"];edited.remove("otherUploads");profiles[i]=edited;}
  doc["profiles"]=profiles;const auto edited=h.settings.save(doc,h.settings.revision());QVERIFY2(!edited.error,qPrintable(edited.error.message));
  const auto uploaded=h.rec("upload",{{"id",id},{"revision",1},{"encrypt",true}});QVERIFY2(!uploaded.error,qPrintable(uploaded.error.message));
  Operation op;QVERIFY(settled(h,id,op));QCOMPARE(op.stateName(),QString("completed"));
  QCOMPARE(op.destination.profileId,QString("test"));QVERIFY(op.items.value(0).encrypted());
  QCOMPARE(h.provider->uploads.load(),1);QCOMPARE(host->uploads.load(),0);
 }
 // #3607: a slow first capability probe gets its own longer deadline, reports
 // an honest timeout/failure message instead of "not available on this
 // installation", skips redundant microphone probing on probe failure, and
 // retries immediately on the next explicit request while keeping definitive
 // unavailability and passive scroll capability polls cached.
 void capabilityProbeTimeoutIsHonestAndRetriesImmediately(){
  QVERIFY(recording::helperProbeMs>recording::helperStartupMs);
  QVERIFY(scroll::helperProbeMs>scroll::helperStartupMs);
  QVERIFY(LocalServer::replyDeadlineMs("recording.prepare")>=recording::helperProbeMs+recording::helperStartupMs+15000);
  QVERIFY(LocalServer::replyDeadlineMs("recording.capabilities")>=recording::helperProbeMs+recording::helperStartupMs+15000);
  QVERIFY(LocalServer::replyDeadlineMs("recording.microphones")>=recording::helperProbeMs+recording::helperStartupMs+15000);
  QVERIFY(LocalServer::replyDeadlineMs("action.invoke")>=scroll::helperProbeMs+scroll::helperStartupMs+scroll::helperCommandMs+15000);
  QVERIFY(LocalServer::replyDeadlineMs("scroll.prepare")>=scroll::helperProbeMs+scroll::helperStartupMs+scroll::helperCommandMs+15000);
  QVERIFY(LocalServer::replyDeadlineMs("scroll.capabilities")>=scroll::helperProbeMs+15000);

  auto writeScript=[](const QString& path,const QByteArray& body){
   QFile f(path);if(!f.open(QIODevice::WriteOnly|QIODevice::Truncate))return false;
   if(f.write(body)!=body.size())return false;
   f.close();
   return f.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
  };
  const QByteArray okCaps=R"({"available":true,"targets":["region","monitor"],"formats":["mp4"],"codecs":{"mp4":["h264"]},"audio":{"system":true,"microphone":true},"overlayExclusion":{}})";
  const QByteArray noEncCaps=R"({"available":false,"reason":"h264_encoder_unusable","message":"No H.264 encoder works.","targets":[],"formats":[],"codecs":{},"audio":{"system":false,"microphone":false},"overlayExclusion":{}})";
  const QByteArray okScroll=R"({"available":true,"injector":"xtest","frames":"ximagesrc","selection":"helper","maxHeight":60000})";
  const QString recTimedOut=putgd::strings::resident::recording_helper_backend::probe_timed_out();
  const QString recFailed=putgd::strings::resident::recording_helper_backend::probe_failed();
  const QString scrollTimedOut=putgd::strings::resident::scroll_helper_backend::probe_timed_out();

  // 1. Slow first probe (> startupMs, < probeMs) succeeds on the first try.
  {
   Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
   const QString script=h.dir.filePath("slow-ok-probe.sh");
   QVERIFY(writeScript(script,"#!/bin/sh\nsleep 0.25\nprintf '%s\\n' '"+okCaps+"'\n"));
   auto realBackend=std::make_unique<RecordingHelperBackend>(script);
   realBackend->setTimeouts(100,putgd::test::scaled(1000),putgd::test::scaled(1000),putgd::test::scaled(1000));
   realBackend->setProbeMs(putgd::test::scaled(3000));
   h.operations->setRecordingBackend(std::move(realBackend));
   const auto caps=h.rec("capabilities");
   QVERIFY2(!caps.error,qPrintable(caps.error.message));
   QVERIFY(caps.result["available"].toBool());
  }

  // 2. Timed-out probe reports honest message/reason (including capabilities & microphones), skips --microphones, and retries immediately.
  {
   Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
   const QString script=h.dir.filePath("timeout-then-ok.sh");
   const QString log=h.dir.filePath("calls.log");
   const QString countFile=h.dir.filePath("count");
   const QByteArray body="#!/bin/sh\nprintf '%s\\n' \"${1:-session}\" >> '"+log.toUtf8()+"'\n"
    "if [ \"$1\" = \"--capabilities\" ]; then\n"
    "  n=$(cat '"+countFile.toUtf8()+"' 2>/dev/null || echo 0)\n"
    "  n=$((n+1)); printf '%s' \"$n\" > '"+countFile.toUtf8()+"'\n"
    "  if [ \"$n\" -le 3 ]; then exec sleep 30; fi\n"
    "  printf '%s\\n' '"+okCaps+"'\n"
    "  exit 0\n"
    "fi\n"
    "exit 0\n";
   QVERIFY(writeScript(script,body));
   auto realBackend=std::make_unique<RecordingHelperBackend>(script);
   realBackend->setTimeouts(putgd::test::scaled(1000),putgd::test::scaled(1000),putgd::test::scaled(1000),putgd::test::scaled(1000));
   realBackend->setProbeMs(putgd::test::scaled(500));
   h.operations->setRecordingBackend(std::move(realBackend));

   const auto first=h.rec("prepare",{{"target",region()},{"format","mp4"},{"audio",QJsonObject{{"microphone",true}}}});
   QCOMPARE(first.error.code,QString("recording_unavailable"));
   QCOMPARE(first.error.details["reason"].toString(),QString("recording_probe_timeout"));
   QCOMPARE(first.error.message,recTimedOut);
   QVERIFY(!first.error.message.contains("not available on this installation"));

   const auto caps=h.rec("capabilities");
   QVERIFY2(!caps.error,qPrintable(caps.error.message));
   QCOMPARE(caps.result["reason"].toString(),QString("recording_probe_timeout"));
   QCOMPARE(caps.result["audio"].toObject()["microphoneReason"].toString(),QString("recording_probe_timeout"));
   QCOMPARE(caps.result["audio"].toObject()["microphoneMessage"].toString(),recTimedOut);

   const auto mics=h.rec("microphones");
   QVERIFY2(!mics.error,qPrintable(mics.error.message));
   QVERIFY(!mics.result["available"].toBool());
   QCOMPARE(mics.result["reason"].toString(),QString("recording_probe_timeout"));
   QCOMPARE(mics.result["message"].toString(),recTimedOut);
   {QFile f(log);QVERIFY(f.open(QIODevice::ReadOnly));QCOMPARE(QString::fromUtf8(f.readAll()).trimmed(),QString("--capabilities\n--capabilities\n--capabilities"));}

   // Immediate retry does not serve the timed-out result from cache.
   const auto second=h.rec("prepare",{{"target",region()},{"format","mp4"}});
   QVERIFY2(!second.error,qPrintable(second.error.message));
   const auto id=second.result["recordingId"].toString();
   QVERIFY(!id.isEmpty());
   (void)h.rec("cancel",{{"id",id}});
   PUTGD_TRY_COMPARE(h.operations->diagnostics()["activeOperations"].toInt(),0);
  }

  // 3. Crashed probe reports honest message and retries; definitive unavailability stays cached.
  {
   Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
   const QString script=h.dir.filePath("fail-then-unavail.sh");
   const QString countFile=h.dir.filePath("count2");
   const QByteArray body="#!/bin/sh\n"
    "n=$(cat '"+countFile.toUtf8()+"' 2>/dev/null || echo 0)\n"
    "n=$((n+1)); printf '%s' \"$n\" > '"+countFile.toUtf8()+"'\n"
    "if [ \"$n\" -eq 1 ]; then exit 1; fi\n"
    "printf '%s\\n' '"+noEncCaps+"'\n";
   QVERIFY(writeScript(script,body));
   auto realBackend=std::make_unique<RecordingHelperBackend>(script);
   realBackend->setProbeMs(putgd::test::scaled(2000));
   h.operations->setRecordingBackend(std::move(realBackend));

   const auto first=h.rec("prepare",{{"target",region()},{"format","mp4"}});
   QCOMPARE(first.error.code,QString("recording_unavailable"));
   QCOMPARE(first.error.details["reason"].toString(),QString("recording_probe_failed"));
   QCOMPARE(first.error.message,recFailed);

   const auto second=h.rec("prepare",{{"target",region()},{"format","mp4"}});
   QCOMPARE(second.error.code,QString("recording_unavailable"));
   QCOMPARE(second.error.details["reason"].toString(),QString("h264_encoder_unusable"));
   QCOMPARE(second.error.message,QString("No H.264 encoder works."));

   // Definitive unavailability stays cached for failedProbeCacheMs (no third spawn).
   const auto third=h.rec("prepare",{{"target",region()},{"format","mp4"}});
   QCOMPARE(third.error.details["reason"].toString(),QString("h264_encoder_unusable"));
   {QFile f(countFile);QVERIFY(f.open(QIODevice::ReadOnly));QCOMPARE(f.readAll().trimmed(),QByteArray("2"));}
  }

  // 4. Scroll probe timeout reports honest message, doesn't loop on passive capabilities, retries on explicit command.
  {
   Harness h;PUTGD_TRY_VERIFY(h.operations->ready());
   const QString script=h.dir.filePath("scroll-timeout-then-ok.sh");
   const QString countFile=h.dir.filePath("scroll-count");
   const QByteArray body="#!/bin/sh\n"
    "n=$(cat '"+countFile.toUtf8()+"' 2>/dev/null || echo 0)\n"
    "n=$((n+1)); printf '%s' \"$n\" > '"+countFile.toUtf8()+"'\n"
    "if [ \"$n\" -eq 1 ]; then exec sleep 30; fi\n"
    "printf '%s\\n' '"+okScroll+"'\n";
   QVERIFY(writeScript(script,body));
   auto scrollBackend=std::make_unique<ScrollHelperBackend>(script);
   scrollBackend->setProbeMs(putgd::test::scaled(500));
   h.operations->setScrollBackend(std::move(scrollBackend));

   const auto first=call(*h.server,"scroll.prepare",{{"rect",QJsonArray{0,0,200,200}}});
   QCOMPARE(first.error.code,QString("scroll_unavailable"));
   QCOMPARE(first.error.details["reason"].toString(),QString("scroll_probe_timeout"));
   QCOMPARE(first.error.message,scrollTimedOut);

   // Passive capabilities() must respect failedProbeCacheMs and not respawn the probe.
   auto readCount=[&]{QFile f(countFile);return f.open(QIODevice::ReadOnly)?f.readAll().trimmed():QByteArray();};
   QCOMPARE(h.operations->scroll().capabilities()["reason"].toString(),QString("scroll_probe_timeout"));
   PUTGD_COMPARE_STEADY(readCount(),QByteArray("1"),50);

   // Explicit scroll.capabilities retries immediately and succeeds.
   const auto second=call(*h.server,"scroll.capabilities",{});
   QVERIFY2(!second.error,qPrintable(second.error.message));
   QVERIFY(second.result["available"].toBool());
   QCOMPARE(readCount(),QByteArray("2"));
  }
 }
 // Another destination that can't take this upload is refused before the export, with the reason, and
 // the operation stays bound to its own destination.
 // Sol R1 S2/S3: cancelling an in-progress saveCopy through recording.review cancelExport
 // is allowed while exporting and returns the recording cleanly to review without a failure
 // or retry banner.
 // #3749: Clear history never deletes files on disk or breaks access to an active
 // recording in review (including after failed saveCopy/export) or a recording/screenshot
 // whose local save failed with its only copy still in artifacts/<opId>/.
 void clearHistoryPreservesActiveRecordingAndUnsavedLocalCopies(){
  Harness h(true);PUTGD_TRY_VERIFY(h.operations->ready());
  ErrorLog errors(*h.operations);h.server->setErrorLog(&errors);
  // 1. Recording stopped in review whose saveCopy fails (unwritable path) and whose
  // staged clip lives under data/recording/<id>/.
  const auto reviewId=reviewing(h);QVERIFY(!reviewId.isEmpty());
  const QString stagedClip=h.dir.filePath("data/recording/"+reviewId+"/clip.mkv");
  QVERIFY(QDir().mkpath(QFileInfo(stagedClip).absolutePath()));
  const QByteArray rawClip="synthetic-raw-recording-bytes";
  {QFile f(stagedClip);QVERIFY(f.open(QIODevice::WriteOnly));QCOMPARE(f.write(rawClip),rawClip.size());}
  const QString blockedFile=h.dir.filePath("blocked-save-target");
  {QFile f(blockedFile);QVERIFY(f.open(QIODevice::WriteOnly));f.write("blocker");}
  QVERIFY(!h.rec("saveCopy",{{"id",reviewId},{"path",blockedFile+"/out.mp4"}}).error);
  PUTGD_TRY_COMPARE(h.state(reviewId),QString("reviewing"));
  QCOMPARE(h.rec("inspect",{{"id",reviewId}}).result["lastExport"].toObject()["status"].toString(),QString("failed"));
  // Clear history while the failed-saveCopy recording is still in review.
  QVERIFY(!call(*h.server,"history.clear",{}).error);
  // (a) Staged clip is untouched on disk.
  {QFile f(stagedClip);QVERIFY(f.open(QIODevice::ReadOnly));QCOMPARE(f.readAll(),rawClip);}
  // (b) Recording stays in review, its operation row stays, and Save Copy still works.
  QCOMPARE(h.state(reviewId),QString("reviewing"));
  {HistoryStore journal(h.operations->databasePath());QCOMPARE(journal.operation(reviewId).stateName(),QString("recording"));}
  const QString goodCopy=h.dir.filePath("saved-after-clear.mp4");
  QVERIFY(!h.rec("saveCopy",{{"id",reviewId},{"path",goodCopy}}).error);
  PUTGD_TRY_COMPARE(h.state(reviewId),QString("reviewing"));
  {QFile f(goodCopy);QVERIFY(f.open(QIODevice::ReadOnly));QCOMPARE(f.readAll(),h.backend->exportBytes);}

  // Finish the first review cleanly before starting a second recording against a blocked archive.
  QVERIFY(!h.rec("cancel",{{"id",reviewId}}).error);
  PUTGD_TRY_COMPARE(h.operations->diagnostics()["activeOperations"].toInt(),0);

  // 2. Recording submitted via Upload in local-only mode whose LocalArchive::save fails
  // (archive root replaced by a regular file): artifacts/<id>/<artifactId> is its only copy.
  const QString archivePath=h.dir.filePath("archive");
  QDir(archivePath).removeRecursively();
  {QFile f(archivePath);QVERIFY(f.open(QIODevice::WriteOnly));f.write("not-a-directory");}
  const auto failedRecId=reviewing(h);QVERIFY(!failedRecId.isEmpty());
  QVERIFY(!h.rec("upload",{{"id",failedRecId},{"revision",1}}).error);
  Operation failedRecOp;QVERIFY(settled(h,failedRecId,failedRecOp));
  QCOMPARE(failedRecOp.stateName(),QString("failed"));
  QCOMPARE(failedRecOp.items.size(),1);
  QCOMPARE(failedRecOp.items[0].local.status,QString("failed"));
  const QString recSpoolPath=failedRecOp.items[0].artifact.path;
  QVERIFY(QFile::exists(recSpoolPath));

  // 3. Screenshot captured in local-only mode whose LocalArchive::save also fails:
  // artifacts/<id>/<artifactId> is its only copy on the computer.
  QImage shot(64,48,QImage::Format_RGB32);shot.fill(QColor(12,120,210));
  h.source.payload={};h.source.payload.kind="image";h.source.payload.image=shot;
  const auto shotInvoked=call(*h.server,"action.invoke",{{"action","region"}});
  QVERIFY2(!shotInvoked.error,qPrintable(shotInvoked.error.message));
  const auto failedShotId=shotInvoked.result["operationId"].toString();
  Operation failedShotOp;QVERIFY(settled(h,failedShotId,failedShotOp));
  QCOMPARE(failedShotOp.stateName(),QString("failed"));
  QCOMPARE(failedShotOp.items.size(),1);
  QCOMPARE(failedShotOp.items[0].local.status,QString("failed"));
  const QString shotSpoolPath=failedShotOp.items[0].artifact.path;
  QVERIFY(QFile::exists(shotSpoolPath));

  // Wait for both local_save errors to land in Error log before clearing history.
  auto findError=[&](const QString& opId){
   const auto page=call(*h.server,"errors.list",{{"operationId",opId}}).result;
   const auto entries=page["entries"].toArray();
   return entries.isEmpty()?QJsonObject{}:entries.first().toObject();
  };
  PUTGD_TRY_VERIFY(!findError(failedRecId).isEmpty());
  PUTGD_TRY_VERIFY(!findError(failedShotId).isEmpty());

  // Clear history now.
  QVERIFY(!call(*h.server,"history.clear",{}).error);

  // (a) Both spool files are still intact on disk with exact bytes.
  {QFile f(recSpoolPath);QVERIFY(f.open(QIODevice::ReadOnly));QCOMPARE(f.readAll(),h.backend->exportBytes);}
  QVERIFY(QFile::exists(shotSpoolPath));
  // (b) Both operations rows survive and Error log still offers Retry, which saves both files
  // once the archive folder is writable again.
  QVERIFY(QFile::remove(archivePath));
  QVERIFY(QDir().mkpath(archivePath));
  for(const QString& opId:{failedRecId,failedShotId}){
   const auto entry=findError(opId);
   QVERIFY(!entry.isEmpty());
   QVERIFY2(entry["nextSteps"].toArray().contains(QJsonValue(QString("retry"))),qPrintable(opId));
   QVERIFY2(entry["nextSteps"].toArray().contains(QJsonValue(QString("save_diagnostics"))),qPrintable(opId));
   const auto retried=call(*h.server,"errors.act",{{"id",entry["id"]},{"action","retry"}});
   QVERIFY2(!retried.error,qPrintable(retried.error.message));
   HistoryStore journal(h.operations->databasePath());
   PUTGD_TRY_COMPARE(journal.operation(opId).items[0].local.status,QString("saved"));
   QVERIFY(QFile::exists(journal.operation(opId).items[0].local.path));
  }
 }
 // #3981: an export that advances exportFraction is never cut off by the stall
 // limit; an export with no or frozen progress times out, keeps the clip, holds
 // new exports until lateResult arrives, cancel still works mid-export, and
 // ordinary commands (stop) keep their fixed deadlines.
 void exportStallLimitFollowsProgress(){
  QCOMPARE(recording::helperExportMs,300000);
  Harness h(true);PUTGD_TRY_VERIFY(h.operations->ready());
  const QString script=h.dir.filePath("fake-export-helper.py");
  const QString modeFile=h.dir.filePath("mode.txt");
  const QString releaseFile=h.dir.filePath("release.txt");
  const int stallMs=putgd::test::scaled(800);
  const double stepSec=double(stallMs)/10000.0;
  const QByteArray py=R"PY(#!/usr/bin/env python3
import json, os, sys, threading, time
MODE_FILE = sys.argv[1]
RELEASE_FILE = sys.argv[2]
STEP_SEC = float(sys.argv[3])
if len(sys.argv) > 4 and sys.argv[4] == "--capabilities":
    print(json.dumps({"available": True, "targets": ["region"], "formats": ["mp4"], "codecs": {"mp4": ["h264"]}, "audio": {"system": False, "microphone": False}, "overlayExclusion": {}}), flush=True)
    sys.exit(0)
seq = 0
lock = threading.Lock()
env = {}
def send(kind, payload):
    global seq
    with lock:
        seq += 1
        frame = {"version": 1, "type": kind, "sequence": str(seq), "payload": payload}
        sys.stdout.write(json.dumps(frame, separators=(",", ":")) + "\n")
        sys.stdout.flush()
def ok(req_id, res):
    send("commandResult", {**env, "requestId": req_id, "ok": True, "result": res})
def progress(frac):
    send("event", {**env, "event": "progress", "exportFraction": frac})
def read_mode():
    try:
        return open(MODE_FILE, "r", encoding="utf-8").read().strip()
    except OSError:
        return "progress"
cancel_ev = threading.Event()
def run_export(req_id, out_path):
    mode = read_mode()
    if mode == "progress":
        for i in range(1, 16):
            if cancel_ev.is_set():
                return
            time.sleep(STEP_SEC)
            progress(i / 15.0)
        with open(out_path, "wb") as f:
            f.write(b"long-export-ok")
        ok(req_id, {"bytes": 14, "durationUs": 6000000})
    elif mode == "stall_silent":
        while not cancel_ev.is_set() and not os.path.exists(RELEASE_FILE):
            time.sleep(0.02)
        if not cancel_ev.is_set():
            ok(req_id, {"bytes": 0, "durationUs": 6000000})
    elif mode == "stall_frozen":
        progress(0.42)
        toggle = False
        while not cancel_ev.is_set() and not os.path.exists(RELEASE_FILE):
            time.sleep(STEP_SEC)
            progress(0.41 if toggle else 0.42)
            toggle = not toggle
        if not cancel_ev.is_set():
            ok(req_id, {"bytes": 0, "durationUs": 6000000})
    elif mode == "cancel_forever":
        i = 1
        while not cancel_ev.is_set():
            time.sleep(STEP_SEC)
            progress(min(0.99, i * 0.05))
            i += 1
for line in sys.stdin:
    msg = json.loads(line)
    kind = msg["type"]
    p = msg["payload"]
    if kind == "bootstrap":
        env = {"role": p["role"], "nonce": p["nonce"], "generation": p["generation"]}
        send("ready", {**env, "build": p["build"]})
    elif kind == "shutdown":
        cancel_ev.set()
        sys.exit(0)
    elif kind == "command":
        cmd = p["command"]
        rid = p["requestId"]
        params = p["params"]
        if cmd == "prepare":
            ok(rid, {"canvas": [1280, 720]})
        elif cmd == "start":
            ok(rid, {"encoder": "fake", "audioEncoder": ""})
        elif cmd == "stop":
            if read_mode() == "stop_with_progress":
                def spam():
                    i = 1
                    while not cancel_ev.is_set():
                        time.sleep(STEP_SEC)
                        progress(min(0.99, i * 0.05))
                        i += 1
                threading.Thread(target=spam, daemon=True).start()
            else:
                ok(rid, {"durationUs": 6000000, "canvas": [1280, 720], "audioSources": {"system": False, "microphone": False}})
        elif cmd == "export":
            threading.Thread(target=run_export, args=(rid, params["output"]), daemon=True).start()
        elif cmd == "cancel":
            cancel_ev.set()
            ok(rid, {})
        else:
            ok(rid, {})
)PY";
  const QString wrapper=h.dir.filePath("fake-export-helper.sh");
  {QFile f(script);QVERIFY(f.open(QIODevice::WriteOnly|QIODevice::Truncate));QCOMPARE(f.write(py),py.size());}
  const QByteArray sh="#!/bin/sh\nexec python3 '"+script.toUtf8()+"' '"+modeFile.toUtf8()+"' '"+releaseFile.toUtf8()+"' '"+QByteArray::number(stepSec,'f',4)+"' \"$@\"\n";
  {QFile f(wrapper);QVERIFY(f.open(QIODevice::WriteOnly|QIODevice::Truncate));QCOMPARE(f.write(sh),sh.size());QVERIFY(f.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));}
  auto writeText=[](const QString& path,const QByteArray& text){QFile f(path);return f.open(QIODevice::WriteOnly|QIODevice::Truncate)&&f.write(text)==text.size();};

  auto realBackend=std::make_unique<RecordingHelperBackend>(wrapper);
  realBackend->setTimeouts(putgd::test::scaled(3000),stallMs,putgd::test::scaled(3000),stallMs);
  realBackend->setProbeMs(putgd::test::scaled(3000));
  h.operations->setRecordingBackend(std::move(realBackend));

  // Prepare -> start -> stop into reviewing.
  QVERIFY(writeText(modeFile,"progress"));
  const auto id=h.prepareReady();QVERIFY(!id.isEmpty());
  QVERIFY(!h.rec("start",{{"id",id}}).error);
  QCOMPARE(h.rec("stop",{{"id",id}}).result["state"].toString(),QString("reviewing"));

  // 1. Progress beyond stallMs (~1.5 * stallMs total) succeeds.
  const QString okCopy=h.dir.filePath("long-ok.mp4");
  QVERIFY2(!h.rec("saveCopy",{{"id",id},{"path",okCopy}}).error,"progressing export starts");
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.state(id),QString("reviewing"),10000);
  {
   const auto last=h.rec("inspect",{{"id",id}}).result["lastExport"].toObject();
   QVERIFY2(last["status"].toString()=="saved",qPrintable(QJsonDocument(last).toJson(QJsonDocument::Compact)));
  }
  {QFile f(okCopy);QVERIFY(f.open(QIODevice::ReadOnly));QCOMPARE(f.readAll(),QByteArray("long-export-ok"));}

  // 2. No progress times out with recording_helper_timeout; second export refused until lateResult arrives.
  QFile::remove(releaseFile);
  QVERIFY(writeText(modeFile,"stall_silent"));
  const QString stallCopy=h.dir.filePath("stall.mp4");
  QVERIFY(!h.rec("saveCopy",{{"id",id},{"path",stallCopy}}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.state(id),QString("reviewing"),10000);
  {
   const auto last=h.rec("inspect",{{"id",id}}).result["lastExport"].toObject();
   QCOMPARE(last["status"].toString(),QString("failed"));
   QCOMPARE(last["error"].toObject()["code"].toString(),QString("recording_helper_timeout"));
  }
  QCOMPARE(h.rec("saveCopy",{{"id",id},{"path",h.dir.filePath("blocked.mp4")}}).error.code,QString("recording_state"));
  // Let the helper emit its late commandResult; RecordingService clears helperExporting.
  QVERIFY(writeText(releaseFile,"go"));
  QVERIFY(writeText(modeFile,"progress"));
  QVERIFY(putgd::test::waitFor([&]{return !h.rec("saveCopy",{{"id",id},{"path",h.dir.filePath("after-late.mp4")}}).error;},10000));
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.state(id),QString("reviewing"),10000);
  {
   const auto last=h.rec("inspect",{{"id",id}}).result["lastExport"].toObject();
   QVERIFY2(last["status"].toString()=="saved",qPrintable(QJsonDocument(last).toJson(QJsonDocument::Compact)));
  }

  // 3. Frozen / non-increasing exportFraction (0.42, 0.41, 0.42...) still times out.
  QFile::remove(releaseFile);
  QVERIFY(writeText(modeFile,"stall_frozen"));
  QVERIFY(!h.rec("saveCopy",{{"id",id},{"path",h.dir.filePath("frozen.mp4")}}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.state(id),QString("reviewing"),10000);
  {
   const auto last=h.rec("inspect",{{"id",id}}).result["lastExport"].toObject();
   QCOMPARE(last["status"].toString(),QString("failed"));
   QCOMPARE(last["error"].toObject()["code"].toString(),QString("recording_helper_timeout"));
  }
  QVERIFY(writeText(releaseFile,"go"));
  QVERIFY(writeText(modeFile,"cancel_forever"));
  QVERIFY(putgd::test::waitFor([&]{return !h.rec("saveCopy",{{"id",id},{"path",h.dir.filePath("cancel-me.mp4")}}).error;},10000));

  // 4. Cancel works cleanly during a long progressing export past stallMs.
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(h.rec("inspect",{{"id",id}}).result["progress"].toObject()["exportFraction"].toDouble()>=0.60,10000);
  const auto cancelled=h.rec("cancel",{{"id",id}});
  QVERIFY2(!cancelled.error,qPrintable(cancelled.error.message));
  QCOMPARE(cancelled.result["state"].toString(),QString("cancelled"));
  PUTGD_TRY_COMPARE(h.operations->diagnostics()["activeOperations"].toInt(),0);

  // 5. Ordinary commands (stop) keep their fixed deadline even if progress events arrive.
  QVERIFY(writeText(modeFile,"stop_with_progress"));
  const auto id2=h.prepareReady();QVERIFY(!id2.isEmpty());
  QVERIFY(!h.rec("start",{{"id",id2}}).error);
  const auto stopped=h.rec("stop",{{"id",id2}});
  QCOMPARE(stopped.error.code,QString("recording_helper_timeout"));
  PUTGD_TRY_COMPARE(h.operations->diagnostics()["activeOperations"].toInt(),0);
 }
};

QTEST_GUILESS_MAIN(RecordingServiceContract)
#include "test_recording_service.moc"
