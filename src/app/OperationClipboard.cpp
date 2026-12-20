#include "OperationService.h"
#include "core/LinkFormat.h"
#include "core/Log.h"
#include "ShortenerClient.h"
#include "core/HistoryStore.h"
#include <algorithm>
#include <QDateTime>
#include <QUuid>
#include <QUrl>
#include <QMap>
#include <QPointer>
#include "putgd/strings/resident.h"

namespace putgd {
namespace {
namespace linkmsg = strings::resident::shorteners;
bool knownShortDomain(const QJsonObject& def,const QUrl& url){
 const auto service=def["service"].toString();
 auto host=url.host().toLower();
 if(host.endsWith('.'))host.truncate(host.size()-1);
 if(!def["domain"].toString().isEmpty()&&host==def["domain"].toString().toLower())return true;
 if(const auto* api=shorteners::service(service);api&&api->customBase){
  const QUrl base(def["baseUrl"].toString());
  const auto port=[](const QUrl& address){return address.port(address.scheme()=="https"?443:80);};
  auto prefix=base.adjusted(QUrl::NormalizePathSegments).path();
  if(!prefix.endsWith('/'))prefix+='/';
  if(host==base.host()&&port(url)==port(base)&&url.adjusted(QUrl::NormalizePathSegments).path().startsWith(prefix))return true;
 }
 return (service=="isgd"&&host=="is.gd")||(service=="vgd"&&host=="v.gd")||
        (service=="tinyurl"&&host=="tinyurl.com")||(service=="bitly"&&host=="bit.ly")||
        (service=="kutt"&&QUrl(def["baseUrl"].toString()).host()=="kutt.to"&&host=="kutt.to");
}
QString clipboardAddress(const ClipboardPayload& payload){
 if(payload.kind!="text"||!payload.bytes.isValidUtf8())return {};
 const auto text=QString::fromUtf8(payload.bytes).trimmed();
 if(text.size()>8192||std::any_of(text.cbegin(),text.cend(),[](QChar c){return c.isSpace()||c.category()==QChar::Other_Control;}))return {};
 const QUrl url(text,QUrl::StrictMode);
 if(!url.isValid()||url.host().isEmpty()||url.authority().contains('@')||
    (url.scheme()!="https"&&url.scheme()!="http"))return {};
 return text;
}
}
void OperationService::shortenClipboard(JsonReply reply) {
 if(shorteningClipboard_){reply({"shortener_busy",linkmsg::busy(),{}},{});return;}
 const auto snapshot=settings_.snapshot();
 const auto def=shorteners::find(snapshot.document,snapshot.document["clipboardShortener"].toString());
 if(def.isEmpty()){reply({"shortener_unset",linkmsg::choose(),{}},{});return;}
 shorteningClipboard_=true;
 const auto ticket=invalidateCopyEligibility();
 const auto revision=source_.clipboardRevision();
 const auto done=[this,reply=std::move(reply)](Error error,QJsonObject result){
  shorteningClipboard_=false;reply(error,result);
 };
 auto read=source_.prepareAcquisition("clipboard",snapshot.limits);
 read(snapshot.limits,[guard=QPointer<OperationService>(this),def,ticket,revision,done](PayloadResult input){
  if(!guard)return;
  QMetaObject::invokeMethod(guard,[guard,def,ticket,revision,done,input=std::move(input)]{
   if(!guard||guard->stopping_)return;
   auto& self=*guard;
   const auto target=clipboardAddress(input.payload);
   if(input.error.code=="clipboard_changed"){done({"copy_suppressed",strings::resident::operation_service::the_clipboard_changed_before_the(),{}},{});return;}
   if(input.error&&input.error.code!="source_unsupported"){done({"clipboard_read",linkmsg::read_failed(),{}},{});return;}
   if(input.error||target.isEmpty()){done({"clipboard_url",linkmsg::one_url(),{}},{});return;}
   const auto eligible=[guard,ticket,revision]{return guard&&ticket==guard->invocation_&&revision==guard->source_.clipboardRevision();};
   if(!eligible()){done({"copy_suppressed",strings::resident::operation_service::the_clipboard_changed_before_the(),{}},{});return;}
   const auto token=self.shortenerCredentials_?shorteners::key(def,*self.shortenerCredentials_):QString{};
   self.background([path=self.databasePath(),def,token,target,cancel=self.shutdownCancel_](Error& error)->QJsonObject{
    HistoryStore store(path);
    if(knownShortDomain(def,QUrl(target))||store.alreadyShortened(target.section('#',0,0),def,error)){
     error={"already_shortened",linkmsg::already_short(),{}};return {};
    }
    if(error)return {};
    const auto result=shorteners::request(def,token,target,cancel,true);
    if(result.error){error=result.error;return {};}
    const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto info=def;info["status"]="shortened";info["url"]=result.url;
    if(!result.deletionId.isEmpty())info["deletionId"]=result.deletionId;
    const QJsonObject record{{"id",id},{"kind","shortenedLink"},{"created",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
       {"name",result.url},{"category","links"},{"mime","text/uri-list"},{"shortening",info},{"originalUrl",target},{"remoteStatus","present"}};
    if(store.saveShortenedLink(record)){error={"history_write",linkmsg::save_failed(),{}};return {};}
    return {{"historyId",id},{"link",result.url},{"shortener",def["id"]}};
   },[guard,done,eligible](Error error,QJsonObject result){
    if(error){done(error,{});return;}
    emit guard->shortenedLinkSaved();
    CopyPayload payload;payload.kind="text";payload.text=result["link"].toString();
    guard->deliverCopy(payload,[done,result](Error error)mutable{
     result["copied"]=!error;
     if(error)result["message"]=error.code=="copy_suppressed"?linkmsg::changed():linkmsg::copy_failed();
     done({},result);
    },eligible);
   });
  },Qt::QueuedConnection);
 });
}

void OperationService::deleteShortLink(const QString& id,JsonReply reply){
 if(!ready_){reply(notReadyError(),{});return;}
 const auto path=databasePath();
 background([id,path](Error& error){return HistoryStore(path).detail(id,&error);},
 [this,path,id,reply](Error error,QJsonObject record){
  if(error){reply(error,{});return;}
  const auto info=record.value("shortening").toObject();
  const auto identity=info["deletionId"].toString();
  if(record["kind"]!="shortenedLink"||record["remoteStatus"]!="present"||identity.isEmpty()){
   reply({"shortener_delete_unavailable",linkmsg::delete_unavailable(),{}},{});return;
  }
  const auto def=shorteners::find(settings_.snapshot().document,info["id"].toString());
  if(def.isEmpty()||shorteners::reference(info)!=shorteners::reference(def)){
   reply({"shortener_changed",linkmsg::delete_changed(),{}},{});return;
  }
  const auto token=shortenerCredentials_?shorteners::key(def,*shortenerCredentials_):QString{};
  if(token.isEmpty()){reply({"shortener_locked",linkmsg::locked(),{}},{});return;}
  background([path,id,identity,def,token,cancel=shutdownCancel_](Error& error)->QJsonObject{
   HistoryStore store(path);
   // Claim exactly this local row before sending. A crash or uncertain reply
   // must not prompt a second delete of a potentially reassigned address.
   if((error=store.changeShortLinkStatus(id,"present","unknown")))return {};
   const auto outcome=shorteners::request(def,token,{},cancel,false,identity);
   error=outcome.error;
   if(!outcome.unknown&&!(error&&cancel->load())){
    if(auto write=store.changeShortLinkStatus(id,"unknown",error?"present":"removed"))error=write;
   }
   return {{"historyId",id},{"removed",!error}};
  },[this,reply](Error e,QJsonObject result){emit shortenedLinkSaved();reply(e,result);});
 });
}

struct OperationService::PendingCopy {
 std::function<CopyPayload()> payload;
 std::function<void(Error)> reply;
 std::function<bool()> eligible;
 CopyPreparation prepare;QStringList operations;std::shared_ptr<CopyPreparationState> preparationState;
 bool upload=false,retryUnsent=false,nativeStarted=false;
};
struct OperationService::UploadCopy {
 Operation operation;
 quint64 epoch=0,revision=0;
 QMap<int,QString> links;
 QSet<QString> seen;
 std::shared_ptr<std::atomic_bool> cancellation;
 std::shared_ptr<UploadCopyGroup> group;
 int pending=0;
 bool finished=false,waitingForGroup=false,recorded=false,copied=false,suppressed=false;
 // What the successful clipboard commits held, for the notice (#2127). With each_link, one link per
 // commit, so several mean the clipboard was written once per link and holds the last (#2289).
 int copiedLinks=0;bool copiedEncrypted=true;
 // Why the automatic copy was refused, for the log record (copyGuard).
 QJsonObject suppression;
 Error error;
 JsonReply reply;
};
struct OperationService::UploadCopyGroup {
 quint64 epoch=0,revision=0;
 int pending=0;
 QMap<quint64,std::weak_ptr<UploadCopy>> members;
 QJsonObject suppression;
};
QJsonObject OperationService::copyGuard(bool stopping,bool cancelled,const char* epochGuard,quint64 epoch,quint64 currentEpoch,quint64 revision,quint64 currentRevision) {
 QString guard;
 if(stopping)guard="stopping";
 else if(cancelled)guard="cancelled";
 else if(epoch!=currentEpoch)guard=QLatin1String(epochGuard);
 else if(revision!=currentRevision)guard="clipboard_changed";
 if(guard.isEmpty())return {};
 return {{"guard",guard},{"revisionAtInvocation",qint64(revision)},{"revisionAtDispatch",qint64(currentRevision)},{"epochAtInvocation",qint64(epoch)},{"epochAtDispatch",qint64(currentEpoch)}};
}
QJsonObject OperationService::nativeCopyGuard(const Error& error) {return {{"guard","native_clipboard"},{"code",error.code},{"message",error.message.left(256)}};}
quint64 OperationService::invalidateCopyEligibility() {
 ++uploadCopyEpoch_;
 if(currentCopy_&&currentCopy_->preparationState)currentCopy_->preparationState->cancelled->store(true);
 for(const auto& copy:std::as_const(copies_))if(copy->preparationState)copy->preparationState->cancelled->store(true);
 source_.invalidateCopyEligibility();
 return ++invocation_;
}
void OperationService::beginUploadCopies(const Operation& op,bool importing) {
 auto state=std::make_shared<UploadCopy>();
 state->operation=op;state->epoch=uploadCopyEpoch_;state->revision=op.clipboardRevision;
 state->cancellation=active_.value(op.id);
 uploadCopies_.insert(op.id,state);
 if(op.settings.uploadClipboardBehavior=="list") {
  if(!collectingUploadGroup_||collectingUploadGroup_->pending==0||collectingUploadGroup_->epoch!=state->epoch||collectingUploadGroup_->revision!=state->revision) {
   collectingUploadGroup_=std::make_shared<UploadCopyGroup>();
   collectingUploadGroup_->epoch=state->epoch;collectingUploadGroup_->revision=state->revision;
  }
  state->group=collectingUploadGroup_;state->waitingForGroup=true;
  ++state->group->pending;state->group->members.insert(op.invocation,state);
 }
 if(importing) {
  clipboardImports_.insert(op.id);
  // An unsent native result may already be awaiting acknowledgement. Pause it
  // before freezing an import, then retry only a confirmed unsent suppression.
  interruptUploadCopy();
 }
 if(currentCopy_&&!currentCopy_->upload){if(currentCopy_->preparationState)currentCopy_->preparationState->cancelled->store(true);source_.invalidateCopyEligibility();}
}
void OperationService::joinUploadCopies(const Operation& op,const QString& with) {
 // Build note 4 (Sol A4): a split's second part joins the first part's copy as it is, whatever moved since.
 const auto first=uploadCopies_.value(with);
 if(!first){beginUploadCopies(op);return;}
 auto state=std::make_shared<UploadCopy>();
 state->operation=op;state->epoch=first->epoch;state->revision=first->revision;
 state->cancellation=active_.value(op.id);
 uploadCopies_.insert(op.id,state);
 if(first->group){state->group=first->group;state->waitingForGroup=true;++state->group->pending;state->group->members.insert(op.invocation,state);}
}
void OperationService::abandonUploadCopies(const QString& id) {
 clipboardImports_.remove(id);
 const auto state=uploadCopies_.take(id);
 if(state&&state->group) {
  auto group=state->group;group->members.remove(state->operation.invocation);
  --group->pending;settleUploadGroup(group);
 }
 pumpCopies();
}
bool OperationService::detachCompletedUploadCopies(const QString& id,JsonReply& pendingReply) {
 const auto state=uploadCopies_.value(id);
 if(!state||!state->group||!state->finished||state->recorded)return false;
 // The upload has finished; only its automatic list is waiting. A deliberate
 // Activity copy takes ownership of the final copy status and any retry reply.
 state->recorded=true;pendingReply=std::move(state->reply);
 // Its finished result was waiting for the list copy; it is reported now, before the
 // explicit copy reports only its copy (#1753).
 emit outcome(state->operation.publicJson());
 state->group->members.remove(state->operation.invocation);
 uploadCopies_.remove(id);releaseActive(id);return true;
}
void OperationService::interruptUploadCopy(const QString& id) {
 if(currentCopy_&&currentCopy_->upload&&currentCopy_->nativeStarted&&(id.isEmpty()||currentCopy_->operations.contains(id))) {
  currentCopy_->retryUnsent=true;source_.invalidateCopyEligibility();
 }
}
void OperationService::uploadLinkReady(const QString& id,const QString& item,int index,const QString& url) {
 const auto state=uploadCopies_.value(id);
 if(!state||state->seen.contains(item)||url.isEmpty())return;
 state->seen.insert(item);state->links.insert(index,url);
 if(state->group)return;
 // #2289: each_link copies every file's link as that file finishes, one link per copy, whatever
 // else the operation holds: the setting is the user's, and a list is what "list" is for.
 queueLinkCopy(state,item,index);
}
void OperationService::queueLinkCopy(const std::shared_ptr<UploadCopy>& state,const QString& item,int index) {
 ++state->pending;
 auto payload=std::make_shared<CopyPayload>();payload->kind="text";
 // Whether the durable item resolved at dispatch is an encrypted one (#2127), for the notice.
 auto encrypted=std::make_shared<bool>(false);
 const auto path=databasePath();const auto id=state->operation.id;const auto format=state->operation.settings.linkFormat;
 queueCopy([payload]{return *payload;},[this,state,index,encrypted](Error error) {
  --state->pending;
  if(!error){state->copied=true;++state->copiedLinks;state->copiedEncrypted&=*encrypted;}
  else if(error.code=="copy_suppressed"){state->suppressed=true;if(state->suppression.isEmpty())state->suppression=nativeCopyGuard(error);}
  else if(error.code=="copy_no_result")state->links.remove(index);
  else state->error=error;
  recordUploadCopy(state);
 },[this,state]{
  // An explicit copy or another history action moves the epoch (invalidateCopyEligibility).
  const auto guard=copyGuard(stopping_,state->cancellation->load(),"superseded",state->epoch,uploadCopyEpoch_,state->revision,source_.clipboardRevision());
  if(!guard.isEmpty())state->suppression=guard;return guard.isEmpty();
 },true,
 [this,path,id,item,payload,encrypted,format](auto ready) {
  // Resolve the durable item again at dispatch, including every resumed copy.
  background([path,id,item,format](Error& error) {
   HistoryStore store(path);const auto op=store.operation(id,&error);QString url;bool sealed=false;
   // #2180: written in the link format the upload started with.
   for(const auto& value:op.items)if(value.artifact.id==item&&value.linkAvailable()){url=linkformat::text(value,format);sealed=value.encrypted();}
   return QJsonObject{{"url",url},{"encrypted",sealed}};
  },[payload,encrypted,ready](Error error,QJsonObject value){payload->text=value["url"].toString();*encrypted=value["encrypted"].toBool();ready(error);});
 },{id});
}
void OperationService::refreshUploadLinks(UploadCopy& state,const Operation& op) {
 state.operation=op;state.links.clear();
 for(int index=0;index<op.items.size();++index) {
  const auto& item=op.items[index];
  if(state.seen.contains(item.artifact.id)&&item.linkAvailable())state.links.insert(index,item.link());
 }
}
void OperationService::finishUploadCopies(Operation op,JsonReply reply) {
 const auto state=uploadCopies_.value(op.id);
 if(!state)return;
 refreshUploadLinks(*state,op);state->reply=std::move(reply);
 // Final receipts also cover reconciliation/retry paths which made no new PUT.
 for(int index=0;index<op.items.size();++index) {
  const auto& item=op.items[index];
  if(item.linkAvailable())uploadLinkReady(op.id,item.artifact.id,index,item.link());
 }
 state->finished=true;
 if(state->group){--state->group->pending;settleUploadGroup(state->group);}
 else recordUploadCopy(state);
}
void OperationService::settleUploadGroup(const std::shared_ptr<UploadCopyGroup>& group) {
 if(group->pending!=0)return;
 if(collectingUploadGroup_==group)collectingUploadGroup_.reset();
 QList<std::shared_ptr<UploadCopy>> members;
 for(const auto& weak:group->members)if(auto state=weak.lock())members.append(state);
 if(members.isEmpty())return;
 const auto path=databasePath();QStringList ids;for(const auto& state:members)ids.append(state->operation.id);
 auto included=std::make_shared<QSet<QString>>();
 queueCopy([members,included] {
  CopyPayload payload;payload.kind="text";QStringList urls;included->clear();
  for(const auto& state:members)if(!state->cancellation->load()&&!state->links.isEmpty()) {
   included->insert(state->operation.id);
   // #2180: each link in its upload's link format, from the durable items read at dispatch.
   const auto& items=state->operation.items;
   for(auto it=state->links.cbegin();it!=state->links.cend();++it)urls.append(it.key()<items.size()?linkformat::text(items[it.key()],state->operation.settings.linkFormat):it.value());
  }
  payload.text=urls.join('\n');return payload;
 },[this,members,included,group](Error error) {
  for(const auto& state:members) {
   state->waitingForGroup=false;
   if(included->contains(state->operation.id)) {
    if(!error){state->copied=true;state->copiedLinks+=int(state->links.size());
     // The durable items the list was built from at dispatch say which links are encrypted.
     for(auto it=state->links.cbegin();it!=state->links.cend();++it)state->copiedEncrypted&=it.key()<state->operation.items.size()&&state->operation.items[it.key()].encrypted();}
    else if(error.code=="copy_suppressed")state->suppressed=true;
    else if(error.code!="copy_no_result")state->error=error;
   }else if(error.code=="copy_suppressed"&&!state->links.isEmpty()&&!state->cancellation->load())state->suppressed=true;
   if(state->suppressed&&state->suppression.isEmpty())state->suppression=group->suppression.isEmpty()?nativeCopyGuard(error):group->suppression;
   recordUploadCopy(state);
  }
 },[this,group]{
  const auto guard=copyGuard(stopping_,false,"superseded",group->epoch,uploadCopyEpoch_,group->revision,source_.clipboardRevision());
  if(!guard.isEmpty())group->suppression=guard;return guard.isEmpty();
 },true,
 [this,path,ids,members](auto ready) {
  // Re-read at dispatch rather than group settlement: a clipboard import or
  // another native commit may hold this list after a known deletion/revocation.
  background([path,ids](Error&) {
   HistoryStore store(path);QJsonArray values;
   for(const auto& id:ids){Error error;auto op=store.operation(id,&error);values.append(QJsonObject{{"operation",op.toJson()},{"error",error.toJson()}});}
   return QJsonObject{{"members",values}};
  },[members,ready](Error error,QJsonObject result) {
   const auto values=result["members"].toArray();
   for(int index=0;index<members.size();++index) {
    const auto state=members[index];const auto value=values[index].toObject();const auto failure=value["error"].toObject();
    if(!failure["code"].toString().isEmpty()){state->links.clear();state->error={failure["code"].toString(),failure["message"].toString(),failure["details"].toObject()};}
    else refreshUploadLinks(*state,Operation::fromJson(value["operation"].toObject()));
   }
   ready(error);
  });
 },ids);
}

void OperationService::recordUploadCopy(const std::shared_ptr<UploadCopy>& state) {
 if(!state->finished||state->pending||state->waitingForGroup||state->recorded)return;
 state->recorded=true;auto op=state->operation;
 if(state->copied&&(state->error||state->suppressed))op.copyStatus="partial";
 else if(state->copied)op.copyStatus="copied";
 else if(state->cancellation->load()||state->links.isEmpty())op.copyStatus="no_result";
 else if(state->error)op.copyStatus="failed";
 else if(state->suppressed)op.copyStatus="suppressed";
 else {
  // A link was available and no copy of it was refused or failed, so none was
  // ever queued. That is a defect, reported as such rather than as a quiet
  // "nothing to copy" (#478).
  state->error={"copy_not_attempted",putgd::strings::resident::operation_clipboard::a_link_was_created_but(),{}};op.copyStatus="failed";
  logging::warning(logOperation(),"Automatic copy not attempted",{{"operationId",op.id},{"action",op.action},{"behavior",op.settings.uploadClipboardBehavior},{"links",state->links.size()}});
 }
 if(state->error)op.error=state->error;
 op.copy={{"links",int(state->links.size())},{"copied",state->copiedLinks},{"encrypted",state->copiedLinks>0&&state->copiedEncrypted}};
 // #2289: several links copied one at a time (each_link) rather than as one list: the clipboard holds the last.
 if(!state->group&&state->copiedLinks>1)op.copy["separately"]=true;
 // Whether its links went in one list with other uploads' (a split request's notice adds the parts up, Sol A6).
 op.copy["listed"]=bool(state->group);
 // #2180: the notice says a Markdown or HTML copy is one.
 if(op.settings.linkFormat!="link")op.copy["format"]=op.settings.linkFormat;
 {
  // One record per upload (#473): the outcome the notification and Activity
  // show, and for a suppressed copy which guard refused it and the revisions
  // it compared. Never the links or the clipboard text.
  QJsonObject fields{{"operationId",op.id},{"action",op.action},{"automatic",true},{"behavior",op.settings.uploadClipboardBehavior},{"copyStatus",op.copyStatus},{"links",state->links.size()},{"cancelled",state->cancellation->load()}};
  if(state->error)fields["error"]=logging::errorFields(state->error);
  if(!state->suppression.isEmpty())fields["suppression"]=state->suppression;
  logging::write(logClipboard(),op.copyStatus=="failed"?QtWarningMsg:QtInfoMsg,"Automatic copy finished",fields);
 }
 const auto path=databasePath();
 background([path,op](Error& error){HistoryStore store(path);error=store.saveOperation(op);return op.publicJson();},[this,state,op](Error error,QJsonObject result) {
  // The copy outcome is a History write too: if it is refused, the row is stale until a restart (#1579).
  if(error.code=="history_io")rememberUnsavedHistory(op.id);
  uploadCopies_.remove(op.id);releaseActive(op.id);
  emit changed(op.id);if(!error){emit outcome(result);emit resultReady(op.id);}
  if(state->reply)state->reply(error,result);
 });
}
void OperationService::acknowledgeCopyRevision(quint64 before,quint64 after) {
 // Advance only snapshots that still expected the overwritten revision. A
 // manual change, even one received before the queued callback, stays distinct.
 for(const auto& state:std::as_const(uploadCopies_)) {
  if(state->revision==before)state->revision=after;
  if(state->group&&state->group->revision==before)state->group->revision=after;
 }
 const auto advance=[before,after](const std::shared_ptr<PendingCopy>& copy){if(copy&&copy->preparationState&&copy->preparationState->revision==before)copy->preparationState->revision=after;};
 advance(currentCopy_);for(const auto& copy:copies_)advance(copy);
}
void OperationService::deliverCopy(const CopyPayload& payload,std::function<void(Error)> reply,std::function<bool()> eligible,bool upload) {
 queueCopy([payload]{return payload;},std::move(reply),std::move(eligible),upload);
}
void OperationService::queueCopy(std::function<CopyPayload()> payload,std::function<void(Error)> reply,std::function<bool()> eligible,bool upload,CopyPreparation prepare,QStringList operations,std::shared_ptr<CopyPreparationState> preparationState) {
 auto request=std::make_shared<PendingCopy>();request->payload=std::move(payload);request->reply=std::move(reply);request->eligible=std::move(eligible);request->upload=upload;request->prepare=std::move(prepare);request->operations=std::move(operations);request->preparationState=std::move(preparationState);
 copies_.enqueue(request);pumpCopies();
}
void OperationService::pumpCopies() {
 if(stopping_||currentCopy_||copies_.isEmpty()||!clipboardImports_.isEmpty())return;
 auto request=copies_.dequeue();currentCopy_=request;QPointer<OperationService> owner(this);
 auto complete=[owner,request](Error error,quint64 before) {
  if(!owner)return;
  QMetaObject::invokeMethod(owner,[owner,request,before,error] {
   if(!owner||owner->stopping_)return;
   owner->currentCopy_.reset();request->nativeStarted=false;
   if(request->retryUnsent&&error.code=="copy_suppressed") {
    request->retryUnsent=false;owner->copies_.prepend(request);
   }else {
    // Copies are serialized, so the frozen receipt still belongs to this
    // request even when its callback arrived on another thread.
    if(!error)if(const auto acknowledged=owner->source_.lastCopyRevision())owner->acknowledgeCopyRevision(before,*acknowledged);
    request->reply(error);
   }
   owner->pumpCopies();owner->scheduleHeapReclamation();
  },Qt::QueuedConnection);
 };
 auto dispatch=[owner,request,complete](Error error) {
  if(!owner||owner->stopping_)return;
  if(!owner->clipboardImports_.isEmpty()) {
   owner->currentCopy_.reset();owner->copies_.prepend(request);return;
  }
  const auto before=owner->source_.clipboardRevision();
  if(error){complete(error,before);return;}
  if(request->eligible&&!request->eligible()){complete({"copy_suppressed",putgd::strings::resident::operation_clipboard::wasnt_copied_because_your_clipboard(),{}},before);return;}
  const auto payload=request->payload();
  if(payload.kind=="text"&&payload.text.isEmpty()){complete({"copy_no_result",putgd::strings::resident::operation_clipboard::no_successful_links_to_copy(),{}},before);return;}
  request->nativeStarted=true;
  owner->source_.copy(payload,[complete,before](Error error){complete(error,before);});
 };
 if(request->prepare)request->prepare(std::move(dispatch));else dispatch({});
}
}
