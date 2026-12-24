#include "UiSession.h"
#include "core/CpuShare.h"
#include <QPointer>
#include <QRunnable>
#include <utility>
#include "putgd/strings/ui.h"
namespace putgd {
UiSession::UiSession(SessionClient& client,QObject* parent):QObject(parent),client_(client){previews_.setMaxThreadCount(1);previews_.setExpiryTimeout(1000);}
UiSession::~UiSession(){previews_.clear();previews_.waitForDone();}
SessionClient::RequestId UiSession::request(const QString& method,const QJsonObject& params,QObject* receiver,SessionClient::Reply reply){return client_.request(method,params,receiver,std::move(reply));}
// History's previews decode one at a time, leaving the desktop its cores. Unhinged
// mode (#1937) decodes one per CPU, as many as half the free memory holds at the
// largest preview (16 megapixels, 64 MiB decoded, twice over while it is scaled).
int UiSession::previewWorkers(bool allCores,int cores,qint64 available){return allCores?cpu::workersWithin(cores,available,128LL*1024*1024):1;}
void UiSession::applySettings(const QJsonObject& settings){document_=settings["document"].toObject();metadata_=settings["metadata"].toObject();
 const bool allCores=document_["preferences"].toObject()["unhingedMode"].toBool(false);previews_.setMaxThreadCount(previewWorkers(allCores,cpu::logicalCpus(),allCores?cpu::memoryAvailable():-1));}
void UiSession::applySnapshot(const QJsonObject& data){const auto previous=revision();const auto wasReady=ready_;applySettings(data["settings"].toObject());diagnostics_=data["diagnostics"].toObject();build_=data["build"].toObject();epoch_=data["residentEpoch"].toString();ready_=data["operationsReady"].toBool();{const auto e=data["operationsError"].toObject();journalError_=ready_?Error{}:Error{e["code"].toString(),e["message"].toString(),e["details"].toObject()};}if(previous!=revision())emit accepted(revision());emit statusChanged();if(!wasReady&&ready_)emit initialized();emit operationsChanged();
 // A credential read or store ended in the resident, whoever started it (#600).
 if(const auto credentials=data["credentials"].toObject();credentials.contains("generation")){const auto previous=std::exchange(credentialGeneration_,credentials["generation"].toInteger());if(previous>=0&&previous!=credentialGeneration_)emit credentialsChanged();}
 if(data["shortenerStatus"].toObject()!=shortenerStatus_){shortenerStatus_=data["shortenerStatus"].toObject();emit shortenerStatusChanged();}
 if(data.contains("destinationCredentials")&&data["destinationCredentials"].toObject()!=destinationCredentials_){destinationCredentials_=data["destinationCredentials"].toObject();emit destinationCredentialsChanged();}
 if(data.contains("destinationStatus")&&data["destinationStatus"].toObject()!=destinationStatus_){destinationStatus_=data["destinationStatus"].toObject();emit destinationStatusChanged();}
 // The error log's revision and counts (#1753): an open Error log page reloads when they change.
 if(data.contains("errorLog")&&data["errorLog"].toObject()!=errorLog_){errorLog_=data["errorLog"].toObject();emit errorLogChanged();}
 // #2179: the page draft's revision and row count; the composer re-reads the draft and History's Page draft (N) follows.
 if(data.contains("pageDraft")&&data["pageDraft"].toObject()!=pageDraft_){pageDraft_=data["pageDraft"].toObject();emit pageDraftChanged();}
}
void UiSession::refreshSnapshot(std::function<void(Error)> callback){
 if(callback)snapshotCallbacks_.append(std::move(callback));
 if(snapshotActive_||mutations_){snapshotPending_=true;return;}
 snapshotActive_=true;snapshotPending_=false;const auto generation=generation_;
 snapshotCallbacks_.append(std::exchange(nextSnapshotCallbacks_,{}));
 request("ui.snapshot",{},this,[this,generation](Error e,QJsonObject data){snapshotActive_=false;if(generation!=generation_){snapshotPending_=true;refreshSnapshot();return;}if(!e)applySnapshot(data);else emit unavailable(e);auto callbacks=std::exchange(snapshotCallbacks_,{});for(auto& cb:callbacks)cb(e);if(snapshotPending_)refreshSnapshot();});
}
void UiSession::refreshSnapshotAfter(std::function<void(Error)> callback){
 if(!snapshotActive_){refreshSnapshot(std::move(callback));return;}
 nextSnapshotCallbacks_.append(std::move(callback));snapshotPending_=true;
}
void UiSession::whenCurrent(std::function<void(Error)> work){
 if(!snapshotActive_&&!snapshotPending_){work({});return;}
 // A snapshot asked for but not sent yet (one is in flight, or a save is) is the next one requested.
 if(snapshotPending_)nextSnapshotCallbacks_.append(std::move(work));else snapshotCallbacks_.append(std::move(work));
}
void UiSession::invalidate(){++generation_;refreshSnapshot();}
void UiSession::saveAsync(const QJsonObject& document,const QString& expected,std::function<void(Result)> callback){
 ++mutations_;++generation_;
 request("settings.save",{{"document",document},{"expectedRevision",expected}},this,[this,callback=std::move(callback)](Error e,QJsonObject data){const auto previous=revision();if(!e)applySettings(data);--mutations_;callback({e,!e}); // Clear the window's dirty flag before publishing our accepted revision.
 if(!e){if(previous!=revision())emit accepted(revision());emit statusChanged();}else snapshotPending_=true;
 if(snapshotPending_)refreshSnapshot();});
}
void UiSession::reloadAsync(std::function<void(Result)> callback){
 ++mutations_;++generation_;request("settings.reload",{},this,[this,callback=std::move(callback)](Error reloadError,QJsonObject){request("settings.get",{},this,[this,reloadError,callback](Error e,QJsonObject data){const auto previous=revision();if(!e)applySettings(data);--mutations_;callback({reloadError?reloadError:e,!reloadError&&!e});if(previous!=revision())emit accepted(revision());emit statusChanged();if(snapshotPending_)refreshSnapshot();});});
}
void UiSession::setShortcutRecording(bool active,QObject* receiver,std::function<void(Error)> reply){
 QPointer<QObject> guard(receiver);
 auto complete=[guard,reply=std::move(reply)](Error error){if(guard&&reply)reply(error);};
 if(!shortcutRecording_){complete({"shortcut_recording_unavailable",putgd::strings::ui::ui_session::put_gd_isnt_connected_reopen(),{}});return;}
 shortcutRecording_(active,std::move(complete));
}
void UiSession::background(std::function<QJsonObject(Error&)> work,QObject* receiver,SessionClient::Reply reply){
 QPointer<QObject> guard(receiver);previews_.start(QRunnable::create([this,guard,work=std::move(work),reply=std::move(reply)]{Error error;auto result=work(error);QMetaObject::invokeMethod(this,[guard,reply,error,result]{if(guard)reply(error,result);},Qt::QueuedConnection);}));
}
}
