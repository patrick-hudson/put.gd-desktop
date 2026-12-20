#include "Operation.h"
#include "Shorteners.h"
#include <QUrl>
#include "Log.h"
#include <QFileInfo>
#include <utility>
namespace putgd {
namespace {
using S=OperationState;
constexpr std::pair<S,const char*> stateNames[]{{S::Accepted,"accepted"},{S::Acquiring,"acquiring"},{S::Editing,"editing"},{S::Recording,"recording"},{S::Recognizing,"recognizing"},
 {S::Stored,"stored"},{S::Running,"running"},{S::Completed,"completed"},{S::Partial,"partial"},{S::Failed,"failed"},{S::Cancelled,"cancelled"},{S::Interrupted,"interrupted"}};
// Every step some code takes today. A journal write that fails after the
// final state was chosen ends the operation failed; Retry starts any finished
// row again, and one a failed journal write left stored or running.
constexpr std::pair<S,S> steps[]{
 {S::Accepted,S::Acquiring},{S::Accepted,S::Recording},{S::Accepted,S::Cancelled},{S::Accepted,S::Failed},{S::Accepted,S::Interrupted},
 {S::Acquiring,S::Editing},{S::Acquiring,S::Recognizing},{S::Acquiring,S::Stored},{S::Acquiring,S::Cancelled},{S::Acquiring,S::Failed},{S::Acquiring,S::Interrupted},
 {S::Editing,S::Acquiring},{S::Editing,S::Cancelled},{S::Editing,S::Failed},{S::Editing,S::Interrupted},
 {S::Recording,S::Acquiring},{S::Recording,S::Cancelled},{S::Recording,S::Failed},{S::Recording,S::Interrupted},
 {S::Recognizing,S::Completed},{S::Recognizing,S::Cancelled},{S::Recognizing,S::Failed},{S::Recognizing,S::Interrupted},
 {S::Stored,S::Running},{S::Stored,S::Completed},{S::Stored,S::Cancelled},{S::Stored,S::Failed},{S::Stored,S::Interrupted},
 {S::Running,S::Completed},{S::Running,S::Partial},{S::Running,S::Cancelled},{S::Running,S::Failed},{S::Running,S::Interrupted},{S::Running,S::Stored},
 {S::Completed,S::Failed},{S::Partial,S::Failed},{S::Cancelled,S::Failed},
 {S::Completed,S::Stored},{S::Partial,S::Stored},{S::Failed,S::Stored},{S::Cancelled,S::Stored},{S::Interrupted,S::Stored},{S::Unknown,S::Stored}};
}
QString operationStateName(OperationState state) {for(const auto& [value,name]:stateNames)if(value==state)return QString::fromLatin1(name);return {};}
OperationState operationState(const QString& name) {for(const auto& [value,text]:stateNames)if(name==QLatin1String(text))return value;return S::Unknown;}
namespace {bool activeValue(S s) {return s==S::Accepted||s==S::Acquiring||s==S::Editing||s==S::Recording||s==S::Recognizing||s==S::Stored||s==S::Running;}}
bool operationStep(OperationState from,OperationState to) {for(const auto& [a,b]:steps)if(a==from&&b==to)return true;return false;}
bool Operation::activeState(const QString& state) {return activeValue(operationState(state));}
bool Operation::active() const {return activeValue(state_);}
QString Operation::stateName() const {return state_==S::Unknown?unknownState_:operationStateName(state_);}
bool Operation::advance(OperationState to) {
 if(to==state_)return true;
 if(to==S::Unknown||!operationStep(state_,to)) {logging::warning(logOperation(),"Operation state step refused",{{"operationId",id},{"from",state_==S::Unknown?QStringLiteral("unknown"):operationStateName(state_)},{"to",operationStateName(to)}});return false;}
 state_=to;unknownState_.clear();return true;
}
// #2436: a put.gd page (an encrypted link or an album) opens safely only over https, or over http on this computer, the
// encrypted-link check's own rule (EncryptCheck.cpp): on plain http anyone on the network path could replace the page.
bool OperationItem::safePageLink(const QString& url) {
 const QUrl link(url,QUrl::StrictMode);
 if(!link.isValid()||link.isRelative()||link.host().isEmpty())return false;
 const auto scheme=link.scheme().toLower();
 return scheme==QLatin1String("https")||(scheme==QLatin1String("http")&&QStringList{"localhost","127.0.0.1","::1"}.contains(link.host().toLower()));
}
bool OperationItem::unsafePageAddress() const {
 if(!(encrypted()||isPage()))return false;
 const auto unsafe=[](const QString& url){return !url.isEmpty()&&!safePageLink(url);};
 return unsafe(receipt.directUrl)||unsafe(encrypt.value("data").toObject().value("receipt").toObject().value("directUrl").toString());
}
void OperationItem::forgetKey() {if(encrypt.isEmpty())return;encrypt["key"]=QString();encrypt["keyForgotten"]=true;}
bool OperationItem::linkAvailable() const {return uploadStatus=="uploaded"&&!receipt.directUrl.isEmpty()&&(!encrypted()||!encrypt.value("key").toString().isEmpty())&&(!(encrypted()||isPage())||safePageLink(receipt.directUrl))&&!QStringList{"pending","unknown","revoked","private","failed","changed"}.contains(shareStatus)&&!QStringList{"removed","already_missing","changed","hidden_version_retained"}.contains(remoteStatus);}
bool OperationItem::shareableRemote(const QString& remote) {return remote.isEmpty()||remote=="present"||remote=="not_requested";}
bool OperationItem::linkFinishable() const {return uploadStatus=="uploaded"&&shareIntent=="create"&&(shareStatus=="unknown"||shareStatus=="private")&&receipt.directUrl.isEmpty()&&shareableRemote(remoteStatus);}
QJsonObject OperationItem::publicPage(QJsonObject page) {
 // #2179: the built file and covered copies are private files; what is said of them is whether they are there.
 if(page.contains("file")){const auto file=page.take("file").toObject();page["built"]=page.value("built").toBool()&&!file.value("path").toString().isEmpty()&&QFileInfo(file.value("path").toString()).size()==qint64(file.value("bytes").toDouble(-1));}
 else page["built"]=false;
 auto items=page.value("items").toArray();for(qsizetype i=0;i<items.size();++i){auto item=items[i].toObject();item.remove("path");items[i]=item;}page["items"]=items;
 page.remove("draft");
 return page;
}
namespace {Error errorFrom(const QJsonObject& o) {return {o["code"].toString(),o["message"].toString(),o["details"].toObject()};}}
Artifact OperationItem::uploadArtifact() const {
 if(encrypted())return Artifact::fromJson(encrypt.value("page").toObject());
 // #2179: a plain page uploads its built file too; a page not built yet has nothing to send.
 if(isPage())return Artifact::fromJson(page.value("file").toObject());
 return artifact;
}
QString OperationItem::link() const {
 if(!linkAvailable())return {};
 return encrypted()?receipt.directUrl+"#"+encrypt.value("key").toString():shorteners::preferred(shortening,receipt.directUrl);
}
QString OperationItem::recordLink(const QJsonObject& record) {
 const auto url=record.value("receipt").toObject().value("directUrl").toString();const auto encrypt=record.value("encrypt").toObject();
 // #2436: a page link only where it opens safely.
 if(!url.isEmpty()&&(encrypt.value("status")==QLatin1String("encrypted")||!record.value("page").toObject().isEmpty())&&!safePageLink(url))return {};
 if(url.isEmpty()||encrypt.value("status")!=QLatin1String("encrypted"))return shorteners::preferred(record["shortening"].toObject(),url);
 const auto key=encrypt.value("key").toString();return key.isEmpty()?QString():url+"#"+key;
}
QJsonObject OperationItem::toJson() const {auto out=QJsonObject{{"artifact",artifact.toJson()},{"uploadStatus",uploadStatus},{"candidate",candidate},{"condition",condition},{"concurrencyToken",concurrencyToken},{"publicationId",publicationId},{"objectReference",objectReference},{"receipt",receipt.toJson()},{"local",local.toJson()},{"remoteStatus",remoteStatus},{"shareStatus",shareStatus},{"shareIntent",shareIntent},{"shareIntentOptions",shareIntentOptions},{"error",error.toJson()},{"phase",phase},{"uploadProgress",uploadProgress?QJsonValue(uploadProgress->toJson()):QJsonValue(QJsonValue::Null)},{"uploadJournal",uploadJournal}};if(!shortening.isEmpty())out["shortening"]=shortening;if(!encrypt.isEmpty())out["encrypt"]=encrypt;if(!page.isEmpty())out["page"]=page;return out;}
OperationItem OperationItem::fromJson(const QJsonObject& o) {OperationItem i; i.shortening=o["shortening"].toObject();i.artifact=Artifact::fromJson(o["artifact"].toObject());i.uploadStatus=o["uploadStatus"].toString();i.candidate=o["candidate"].toString();i.condition=o["condition"].toString();i.concurrencyToken=o["concurrencyToken"].toString();i.publicationId=o["publicationId"].toString();i.objectReference=o["objectReference"].toObject();i.receipt=StorageReceipt::fromJson(o["receipt"].toObject());i.local=LocalCopy::fromJson(o["local"].toObject());i.remoteStatus=o["remoteStatus"].toString();i.shareStatus=o["shareStatus"].toString("not_requested");i.shareIntent=o["shareIntent"].toString();i.shareIntentOptions=o["shareIntentOptions"].toObject();i.error=errorFrom(o["error"].toObject());i.phase=o["phase"].toString(i.uploadStatus);i.uploadProgress=UploadProgress::fromJson(o["uploadProgress"].toObject());i.uploadJournal=o["uploadJournal"].toObject();i.encrypt=o["encrypt"].toObject();i.page=o["page"].toObject();return i;}
UploadRequest OperationItem::uploadRequest(const Destination& d,std::optional<int> timeout) const {return {d,uploadArtifact(),candidate,publicationId,condition,objectReference,concurrencyToken,{},{},timeout,uploadJournal};}
QJsonObject Operation::toJson() const {QJsonArray array; for(const auto& i:items) array.append(i.toJson()); QJsonObject out{{"note",note},{"id",id},{"action",action},{"state",stateName()},{"phase",phase},{"settingsRevision",settingsRevision},{"settings",settings.document},{"destination",destination.toJson()},{"requestTimeoutMs",requestTimeoutMs?QJsonValue(*requestTimeoutMs):QJsonValue(QJsonValue::Null)},{"created",created},{"items",array},{"invocation",QString::number(invocation)},{"clipboardRevision",QString::number(clipboardRevision)},{"copyStatus",copyStatus},{"cancelled",cancelled},{"error",error.toJson()}};if(!sensitive.isEmpty())out["sensitive"]=sensitive;if(!style.isEmpty())out["style"]=style;if(!encrypt.isEmpty())out["encrypt"]=encrypt;if(!copy.isEmpty())out["copy"]=copy;if(!request.isEmpty())out["request"]=request;return out;}
QJsonObject Operation::publicJson() const {
 auto result=toJson();
 result.remove("settings");
 // A request that split (image-only council 2026-12-08): every part's operation, this one included.
 if(const auto parts=request.value("parts").toArray();parts.size()>1)result["operations"]=parts;
 auto array=result["items"].toArray();
 for(qsizetype index=0;index<array.size();++index) {
  auto item=array[index].toObject();
  auto artifact=item["artifact"].toObject();
  artifact.remove("path");
  item["artifact"]=artifact;
  item.remove("uploadJournal");
  // A host's delete keys delete the upload by themselves: they stay in History's store only.
  item["objectReference"]=StorageReceipt::publicReference(item.value("objectReference").toObject());
  item["receipt"]=StorageReceipt::publicReceipt(item.value("receipt").toObject());
  // An encrypted item's private files stay private too.
  // #2436: a key leaves put.gd only inside a link that is safe to give out (link()), never on its own.
  if(item.contains("encrypt")){auto encrypt=item["encrypt"].toObject();encrypt.remove("key");auto page=encrypt["page"].toObject();page.remove("path");encrypt["page"]=page;
   if(encrypt.contains("data")){auto data=encrypt["data"].toObject();auto file=data["artifact"].toObject();file.remove("path");data["artifact"]=file;data.remove("uploadJournal");encrypt["data"]=data;}
   item["encrypt"]=encrypt;}
  if(item.contains("page"))item["page"]=OperationItem::publicPage(item["page"].toObject());
  // #2436: a page link that isn't safe to give out isn't shown either.
  // The link to open or copy, with an encrypted link's key after #, only where it is safe to give out (link()).
  item["link"]=items[index].link();
  array[index]=item;
 }
 result["items"]=array;
 return result;
}
Operation Operation::fromJson(const QJsonObject& o) {Operation op;op.note=o["note"].toString();op.id=o["id"].toString();op.action=o["action"].toString();const auto state=o["state"].toString();op.state_=operationState(state);if(op.state_==S::Unknown)op.unknownState_=state;op.phase=o["phase"].toString(state);op.settingsRevision=o["settingsRevision"].toString();op.settings=Settings::fromValidated(o["settings"].toObject());op.destination=Destination::fromJson(o["destination"].toObject());const auto timeout=o["requestTimeoutMs"].toInt();if(timeout>=1000)op.requestTimeoutMs=timeout;op.created=o["created"].toString();for(const auto& i:o["items"].toArray()) op.items.append(OperationItem::fromJson(i.toObject()));op.invocation=o["invocation"].toString().toULongLong();op.clipboardRevision=o["clipboardRevision"].toString().toULongLong();op.copyStatus=o["copyStatus"].toString();op.cancelled=o["cancelled"].toBool();op.error=errorFrom(o["error"].toObject());op.sensitive=o["sensitive"].toObject();op.style=o["style"].toObject();op.encrypt=o["encrypt"].toObject();op.copy=o["copy"].toObject();op.request=o["request"].toObject();return op;}
}
