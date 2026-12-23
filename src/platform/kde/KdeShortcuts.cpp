#include "KdeShortcuts.h"
#include "KdeShortcutNormalization.h"
#include "core/Settings.h"
#include "core/SaveFile.h"
#include <QDBusConnection>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusObjectPath>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <memory>
#include "putgd/strings/platform.h"
namespace putgd {
QDBusArgument& operator<<(QDBusArgument& a,const KdeKeySequence& s){a.beginStructure();a<<s.keys;a.endStructure();return a;}
const QDBusArgument& operator>>(const QDBusArgument& a,KdeKeySequence& s){s.keys.clear();a.beginStructure();a.beginArray();while(!a.atEnd()){int key;a>>key;if(s.keys.size()<4)s.keys.append(key);}a.endArray();a.endStructure();while(s.keys.size()<4)s.keys.append(0);return a;}
namespace {
const QString service=QStringLiteral("org.kde.kglobalaccel"),path=QStringLiteral("/kglobalaccel"),iface=QStringLiteral("org.kde.KGlobalAccel"),component=QStringLiteral("putgd");
const QString layoutService=QStringLiteral("org.kde.keyboard"),layoutPath=QStringLiteral("/Layouts"),layoutInterface=QStringLiteral("org.kde.KeyboardLayouts");
QStringList actionId(const QString& action){const auto label=Settings::actionLabel(action);return {component,action,QStringLiteral("put.gd"),label.isEmpty()?action:label};}
KdeKeySequence wire(const QKeySequence& seq){KdeKeySequence out;for(int i=0;i<4;++i)out.keys.append(i<seq.count()?seq[i].toCombined():0);return out;}
QString text(const KdeKeySequence& s){int keys[4]={};for(int i=0;i<std::min(4,int(s.keys.size()));++i)keys[i]=s.keys[i];return QKeySequence(keys[0],keys[1],keys[2],keys[3]).toString(QKeySequence::PortableText);}
QJsonArray actualArray(const QList<KdeKeySequence>& keys){QJsonArray out;for(const auto& key:keys){const auto s=text(key);if(!s.isEmpty())out.append(s);}return out;}
bool hasActiveKey(const QList<KdeKeySequence>& keys){return !actualArray(keys).isEmpty();}
bool sameKeys(const QList<KdeKeySequence>& a,const QList<KdeKeySequence>& b){
 if(a.size()!=b.size())return false;
 for(int i=0;i<a.size();++i)if(a[i].keys!=b[i].keys)return false;
 return true;
}
QDBusPendingCall call(const QString& method,const QVariantList& args={}){auto m=QDBusMessage::createMethodCall(service,path,iface,method);m.setArguments(args);m.setAutoStartService(false);return QDBusConnection::sessionBus().asyncCall(m,3000);}
}
KdeShortcuts::KdeShortcuts(QObject* parent):QObject(parent),watcher_(service,QDBusConnection::sessionBus(),QDBusServiceWatcher::WatchForOwnerChange,this),layoutWatcher_(layoutService,QDBusConnection::sessionBus(),QDBusServiceWatcher::WatchForOwnerChange,this){
 layoutRetry_.setSingleShot(true);layoutRetry_.setInterval(3000);connect(&layoutRetry_,&QTimer::timeout,this,&KdeShortcuts::queryLayout);
 qDBusRegisterMetaType<KdeKeySequence>();qDBusRegisterMetaType<QList<KdeKeySequence>>();
 QDBusConnection::sessionBus().connect(service,path,iface,"yourShortcutsChanged",this,SLOT(shortcutsChanged(QStringList,QList<putgd::KdeKeySequence>)));
 QDBusConnection::sessionBus().connect(layoutService,layoutPath,layoutInterface,"layoutChanged",this,SLOT(layoutChanged(uint)));
 QDBusConnection::sessionBus().connect(layoutService,layoutPath,layoutInterface,"layoutListChanged",this,SLOT(layoutsChanged()));
 connect(&layoutWatcher_,&QDBusServiceWatcher::serviceOwnerChanged,this,[this]{refreshLayout();});
 connect(&watcher_,&QDBusServiceWatcher::serviceOwnerChanged,this,[this]{available_=false;apiReady_=false;if(!componentPath_.isEmpty())QDBusConnection::sessionBus().disconnect(service,componentPath_,"org.kde.kglobalaccel.Component","globalShortcutPressed",this,SLOT(pressed(QString,QString,qlonglong)));componentPath_.clear();if(recording_)setRecording(true,[](Error){});else bind(requested_);});
}
KdeShortcuts::~KdeShortcuts(){if(keymap_)xkb_keymap_unref(keymap_);for(auto it=requested_.cbegin();it!=requested_.cend();++it)call("setInactive",{actionId(it.key())});}
void KdeShortcuts::setStatePath(const QString& path){
 statePath_=path;
 loadState();
}
void KdeShortcuts::loadState(){
 lastApplied_.clear();lastAppliedWire_.clear();previous_.clear();desktopChanged_.clear();
 if(statePath_.isEmpty())return;
 QFile file(statePath_);
 if(!file.open(QIODevice::ReadOnly))return;
 const auto doc=QJsonDocument::fromJson(file.read(256*1024));
 if(!doc.isObject())return;
 const auto actions=doc.object()["actions"].toObject();
 for(auto it=actions.begin();it!=actions.end();++it){
  const auto obj=it.value().toObject();
  if(obj.contains("lastApplied"))lastApplied_[it.key()]=obj["lastApplied"].toString();
  if(obj.contains("wire")&&obj["wire"].isArray()){
   QList<KdeKeySequence> wireList;
   for(const auto& item:obj["wire"].toArray()){
    if(!item.isArray())continue;
    KdeKeySequence seq;
    for(const auto& k:item.toArray())if(seq.keys.size()<4)seq.keys.append(k.toInt());
    while(seq.keys.size()<4)seq.keys.append(0);
    wireList.append(seq);
   }
   lastAppliedWire_[it.key()]=wireList;
  }
  if(obj["desktopChanged"].toBool()){
   desktopChanged_.insert(it.key());
   if(obj.contains("previous"))previous_[it.key()]=obj["previous"].toString();
  }
 }
}
void KdeShortcuts::saveState() const{
 if(statePath_.isEmpty())return;
 QJsonObject actions;
 QSet<QString> keys;
 for(auto it=lastApplied_.cbegin();it!=lastApplied_.cend();++it)keys.insert(it.key());
 for(const auto& k:desktopChanged_)keys.insert(k);
 for(const auto& k:keys){
  QJsonObject obj;
  if(lastApplied_.contains(k))obj["lastApplied"]=lastApplied_.value(k);
  if(lastAppliedWire_.contains(k)){
   QJsonArray wireArr;
   for(const auto& seq:lastAppliedWire_.value(k)){
    QJsonArray seqArr;for(int v:seq.keys)seqArr.append(v);
    wireArr.append(seqArr);
   }
   obj["wire"]=wireArr;
  }
  if(desktopChanged_.contains(k)){obj["desktopChanged"]=true;obj["previous"]=previous_.value(k);}
  actions[k]=obj;
 }
 QDir().mkpath(QFileInfo(statePath_).absolutePath());
 QSaveFile file(statePath_);
 file.setDirectWriteFallback(false);
 if(!file.open(QIODevice::WriteOnly))return;
 file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
 file.write(QJsonDocument(QJsonObject{{"version",1},{"actions",actions}}).toJson(QJsonDocument::Indented));
 putgd::commitSaved(file);
}
void KdeShortcuts::setKeyboardMap(xkb_keymap* map){
 if(map==keymap_)return;
 if(map)xkb_keymap_ref(map);
 if(keymap_)xkb_keymap_unref(keymap_);
 keymap_=map;refreshLayout();
}
void KdeShortcuts::layoutChanged(uint index){
 layoutRetry_.stop();layoutRetryMs_=3000;++layoutGeneration_;
 if(keymap_&&index<xkb_keymap_num_layouts(keymap_)){applyLayout(index);return;}
 refreshLayout();
}
void KdeShortcuts::layoutsChanged(){refreshLayout();}
void KdeShortcuts::refreshLayout(){
 layoutRetry_.stop();layoutRetryMs_=3000;++layoutGeneration_;
 // A sole compositor group is unambiguous, independent of its language or
 // whether Plasma provides a layout-switching D-Bus service.
 if(keymap_&&xkb_keymap_num_layouts(keymap_)==1){applyLayout(0);return;}
 layout_=XKB_LAYOUT_INVALID;bind(requested_);
 if(keymap_)queryLayout();
}
void KdeShortcuts::queryLayout(){
 if(!keymap_)return;
 const auto generation=layoutGeneration_;
 auto message=QDBusMessage::createMethodCall(layoutService,layoutPath,layoutInterface,"getLayout");
 message.setAutoStartService(false);
 auto* pending=new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message,3000),this);
 connect(pending,&QDBusPendingCallWatcher::finished,this,[this,pending,generation]{
  const QDBusPendingReply<uint> result=*pending;pending->deleteLater();
  if(generation!=layoutGeneration_||!keymap_)return;
  if(result.isError()||result.value()>=xkb_keymap_num_layouts(keymap_)){
   // Retrying discovery does not repeat teardown or diagnostics publication.
   layoutRetry_.start(layoutRetryMs_);layoutRetryMs_=std::min(60000,layoutRetryMs_*2);return;
  }
  layoutRetry_.stop();layoutRetryMs_=3000;applyLayout(result.value());
 });
}
void KdeShortcuts::applyLayout(xkb_layout_index_t layout){
 layout_=layout;
 if(recording_){bind(requested_);return;}
 if(!apiReady_){bind(requested_);return;}
 const auto generation=++generation_;available_=true;unavailableError_.clear();
 for(auto it=requested_.cbegin();it!=requested_.cend();++it){
  const auto normalized=normalizeKdeShortcut(QKeySequence::fromString(it.value(),QKeySequence::PortableText),keymap_,layout_);
  auto item=status_.value(it.key()).toObject();const auto state=item["state"].toString();
  if(state=="changed"||state=="removed"){item["layout"]=int(layout_);status_[it.key()]=item;continue;}
  if(normalized.error.isEmpty()&&effective_.contains(it.key())&&effective_[it.key()]==normalized.sequence&&
     (state=="bound"||state=="unbound"||state=="shortcut_conflict")){
   item["layout"]=int(layout_);status_[it.key()]=item;continue;
  }
  // Keep unaffected confirmed registrations live; only changed or incomplete
  // registrations need a new request. Generation guards fence old replies.
  call("setInactive",{actionId(it.key())});effective_.remove(it.key());
  status_[it.key()]=QJsonObject{{"requested",it.value()},{"state","pending"},{"bound",false}};
  const auto actionGen=++actionGeneration_[it.key()];
  bindOne(it.key(),it.value(),generation,actionGen,false,false);
 }
 // Preserved bindings still need a live event subscription. A layout change
 // invalidates any older pending component lookup as well as setter replies.
 if(componentPath_.isEmpty())connectComponent(generation);
 emit changed();
}
void KdeShortcuts::setRecording(bool active,std::function<void(Error)> reply){
 if(!active){recording_=false;bind(requested_,std::move(reply));return;}
 recording_=true;const auto generation=++generation_;
 for(auto it=requested_.cbegin();it!=requested_.cend();++it)status_[it.key()]=QJsonObject{{"requested",it.value()},{"bound",false},{"state","recording"}};
 emit changed();
 if(requested_.isEmpty()){if(reply)reply({});return;}
 auto remaining=std::make_shared<int>(requested_.size());auto error=std::make_shared<Error>();
 for(auto it=requested_.cbegin();it!=requested_.cend();++it){
  auto* pending=new QDBusPendingCallWatcher(call("setInactive",{actionId(it.key())}),this);
  connect(pending,&QDBusPendingCallWatcher::finished,this,[this,pending,generation,remaining,error,reply]{
   QDBusPendingReply<> result=*pending;pending->deleteLater();
   if(generation!=generation_)*error={"shortcut_recording_interrupted",putgd::strings::platform::failure::hotkey_config_changed(),{}};
   else if(result.isError())*error={"shortcut_recording_failed",putgd::strings::platform::kde_shortcuts::kde_did_not_acknowledge_pausing(),{}};
   if(--*remaining==0&&reply)reply(*error);
  });
 }
}
void KdeShortcuts::rebind(std::function<void(Error)> reply){
 bind(requested_,std::move(reply));
}
void KdeShortcuts::restoreShortcut(const QString& action,std::function<void(Error)> reply){
 if(recording_){if(reply)reply({"shortcut_recording_interrupted",putgd::strings::platform::failure::stop_before_restore(),{}});return;}
 if(!requested_.contains(action)){if(reply)reply({"invalid_request",putgd::strings::platform::kde_shortcuts::unknown_hotkey_action(),{}});return;}
 if(!available_||!apiReady_||!keymap_||layout_==XKB_LAYOUT_INVALID){if(reply)reply({"shortcut_unavailable",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt(),{}});return;}
 const auto target=previous_.value(action,requested_.value(action));
 requested_[action]=target;
 const auto generation=generation_;const auto actionGen=++actionGeneration_[action];
 auto item=status_.value(action).toObject();item["state"]="pending";item["requested"]=target;status_[action]=item;emit changed();
 bindOne(action,target,generation,actionGen,true,true,std::move(reply));
}
void KdeShortcuts::clearShortcut(const QString& action,std::function<void(Error)> reply){
 if(recording_){if(reply)reply({"shortcut_recording_interrupted",putgd::strings::platform::failure::stop_before_clear(),{}});return;}
 if(!requested_.contains(action)){if(reply)reply({"invalid_request",putgd::strings::platform::kde_shortcuts::unknown_hotkey_action(),{}});return;}
 if(!available_||!apiReady_||!keymap_||layout_==XKB_LAYOUT_INVALID){if(reply)reply({"shortcut_unavailable",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt(),{}});return;}
 requested_[action]=QString{};
 const auto generation=generation_;const auto actionGen=++actionGeneration_[action];
 auto item=status_.value(action).toObject();item["state"]="pending";item["requested"]=QString{};status_[action]=item;emit changed();
 bindOne(action,QString{},generation,actionGen,true,false,std::move(reply));
}
void KdeShortcuts::bind(const QHash<QString,QString>& desired,std::function<void(Error)> reply){
 // An explicit change in put.gd (live or made offline while stopped) clears any desktop override for that action.
 bool stateChanged=false;
 for(auto it=desired.cbegin();it!=desired.cend();++it){
  const bool changedLive=requested_.contains(it.key())&&requested_.value(it.key())!=it.value();
  const bool changedOffline=!requested_.contains(it.key())&&lastApplied_.contains(it.key())&&lastApplied_.value(it.key())!=it.value();
  if(changedLive||changedOffline){
   if(desktopChanged_.remove(it.key())|previous_.remove(it.key())|desktopActual_.remove(it.key()))stateChanged=true;
  }
 }
 if(stateChanged)saveState();
 if(recording_){requested_=desired;status_={};for(auto it=desired.cbegin();it!=desired.cend();++it)status_[it.key()]=QJsonObject{{"requested",it.value()},{"bound",false},{"state","recording"}};emit changed();if(reply)reply({});return;}
 ++generation_;const auto generation=generation_;for(auto it=requested_.cbegin();it!=requested_.cend();++it)call("setInactive",{actionId(it.key())});requested_=desired;status_={};effective_.clear();available_=false;unavailableError_.clear();
 for(auto it=desired.cbegin();it!=desired.cend();++it)status_[it.key()]=QJsonObject{{"requested",it.value()},{"state","pending"},{"bound",false}};
 if(!keymap_||layout_==XKB_LAYOUT_INVALID){
  unavailableError_=putgd::strings::platform::kde_shortcuts::waiting_the_compositor_keyboard_map();
  for(auto it=desired.cbegin();it!=desired.cend();++it)status_[it.key()]=QJsonObject{{"requested",it.value()},{"state","shortcut_unavailable"},{"bound",false},{"error",unavailableError_}};
  emit changed();if(reply)reply({"shortcut_unavailable",putgd::strings::platform::kde_shortcuts::waiting_for_keymap(),{}});return;
 }
 auto m=QDBusMessage::createMethodCall(service,path,"org.freedesktop.DBus.Introspectable","Introspect");m.setAutoStartService(false);auto* pending=new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(m,3000),this);
 connect(pending,&QDBusPendingCallWatcher::finished,this,[this,pending,generation,complete=std::move(reply)]{QDBusPendingReply<QString> reply=*pending;pending->deleteLater();if(generation!=generation_){if(complete)complete({"shortcut_recording_interrupted",putgd::strings::platform::kde_shortcuts::hotkey_configuration_changed(),{}});return;}
  available_=!reply.isError()&&reply.value().contains("name=\"setShortcutKeys\"");apiReady_=available_;
  if(!available_){
   unavailableError_=putgd::strings::platform::kde_shortcuts::current_kglobalaccel_shortcut_api_is();
   for(auto it=requested_.cbegin();it!=requested_.cend();++it)status_[it.key()]=QJsonObject{{"requested",it.value()},{"state","shortcut_unavailable"},{"bound",false},{"error",unavailableError_}};
   emit changed();if(complete)complete({"shortcut_unavailable",putgd::strings::platform::kde_shortcuts::kde_global_shortcuts_are_unavailable(),{}});return;
  }
  unavailableError_.clear();
  if(requested_.isEmpty()){if(complete)complete({});}
  auto remaining=std::make_shared<int>(requested_.size());auto error=std::make_shared<Error>();auto refused=std::make_shared<QStringList>();
  for(auto it=requested_.cbegin();it!=requested_.cend();++it){
   const auto actionGen=++actionGeneration_[it.key()];
   bindOne(it.key(),it.value(),generation,actionGen,false,false,[this,action=it.key(),generation,refused,remaining,error,complete](Error result){
    if(result.code=="shortcut_conflict")refused->append(action);
    else if(result)*error=result;
    if(--*remaining>0)return;
    // Actions that trade hotkeys: Plasma refuses a key that another action still holds, and leaves the refused
    // action without one. Now all have let go of their old keys, so ask once more (#3160).
    if(refused->isEmpty()||generation!=generation_){if(complete)complete(*error);return;}
    *remaining=refused->size();
    for(const auto& again:std::as_const(*refused))
     bindOne(again,requested_.value(again),generation,++actionGeneration_[again],true,false,[remaining,error,complete](Error result){if(result)*error=result;if(--*remaining==0&&complete)complete(*error);});
   });
  }
  emit changed();
 });emit changed();
}
void KdeShortcuts::bindOne(QString action,QString requested,quint64 generation,quint64 actionGen,bool forceWrite,bool isRestore,std::function<void(Error)> complete){
 const QKeySequence configured=QKeySequence::fromString(requested,QKeySequence::PortableText);
 const auto normalized=normalizeKdeShortcut(configured,keymap_,layout_);
 const auto seq=normalized.sequence;
 const bool invalid=!requested.isEmpty()&&(configured.isEmpty()||configured[0].key()==Qt::Key_unknown||configured[0].key()==0);
 if(invalid||!normalized.error.isEmpty()){
  const auto error=invalid?QString("shortcut_invalid"):normalized.error;
  const auto state=error=="shortcut_ambiguous"?QString("shortcut_unmapped"):error;
  effective_.remove(action);status_[action]=QJsonObject{{"requested",requested},{"bound",false},{"state",state},{"error",error}};emit changed();if(complete)complete({error,putgd::strings::platform::failure::hotkey_restore_failed(),{}});return;
 }
 effective_[action]=seq;
 const auto desired=seq.isEmpty()?QList<KdeKeySequence>{}:QList<KdeKeySequence>{wire(seq)};
 const auto prevEntry=status_.value(action).toObject();
 const auto cachedPrior=desktopActual_.value(action);
 const bool hadPriorActive=isRestore||hasActiveKey(cachedPrior)||(prevEntry["bound"].toBool()&&!prevEntry["actual"].toArray().isEmpty());
 auto stale=[this,generation,action,actionGen]{return generation!=generation_||actionGeneration_.value(action)!=actionGen;};
 auto publishDesktop=[this,action,requested,seq,generation,complete](const QList<KdeKeySequence>& desktopKeys){
  const QString prev=previous_.contains(action)?previous_.value(action):lastApplied_.value(action,requested);
  const bool removed=!hasActiveKey(desktopKeys);
  desktopChanged_.insert(action);previous_[action]=prev;desktopActual_[action]=removed?QList<KdeKeySequence>{}:desktopKeys;saveState();
  QJsonObject entry{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},
                    {"actual",actualArray(desktopKeys)},{"bound",!removed},{"state",removed?QStringLiteral("removed"):QStringLiteral("changed")},
                    {"previous",prev},{"settings",putgd::strings::platform::kde_shortcuts::system_settings()}};
  status_[action]=entry;emit changed();connectComponent(generation);
  if(complete)complete({});
 };
 auto applyWrite=[this,action,requested,seq,desired,generation,actionGen,isRestore,hadPriorActive,stale,complete](const QList<KdeKeySequence>& priorActual){
  auto* setter=new QDBusPendingCallWatcher(call("setShortcutKeys",{actionId(action),QVariant::fromValue(desired),uint(6)}),this);
  connect(setter,&QDBusPendingCallWatcher::finished,this,[this,setter,action,requested,seq,desired,generation,isRestore,hadPriorActive,priorActual,stale,complete]{
   QDBusPendingReply<QList<KdeKeySequence>> result=*setter;setter->deleteLater();
   if(stale()){if(complete)complete({"shortcut_recording_interrupted",putgd::strings::platform::kde_shortcuts::hotkey_configuration_changed(),{}});return;}
   if(result.isError()){
    status_[action]=QJsonObject{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},{"actual",QJsonArray{}},{"bound",false},{"state","shortcut_unavailable"}};
    emit changed();if(complete)complete({"shortcut_unavailable",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt(),{}});return;
   }
   const auto actual=result.value();
   const bool matches=sameKeys(actual,desired);
   if(matches){
    lastApplied_[action]=requested;lastAppliedWire_[action]=actual;desktopChanged_.remove(action);previous_.remove(action);desktopActual_.remove(action);saveState();
    const QString state=desired.isEmpty()?QStringLiteral("unbound"):QStringLiteral("bound");
    status_[action]=QJsonObject{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},{"actual",actualArray(actual)},{"bound",!desired.isEmpty()},{"state",state}};
    emit changed();connectComponent(generation);
    if(complete)complete({});
    return;
   }
   const auto reportKept=[this,action,requested,seq,generation,isRestore,complete](const QList<KdeKeySequence>& kept){
    QJsonObject entry{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},{"actual",actualArray(kept)},{"bound",true},{"state","change_failed"}};
    if(isRestore&&previous_.contains(action))entry["previous"]=previous_.value(action);
    entry["settings"]=putgd::strings::platform::kde_shortcuts::system_settings();
    desktopActual_[action]=kept;
    status_[action]=entry;emit changed();connectComponent(generation);
    if(complete)complete({"shortcut_conflict",putgd::strings::platform::failure::shortcut_conflict(),{}});
   };
   const auto reportConflict=[this,action,requested,seq,generation,complete](const QList<KdeKeySequence>& actualKeys){
    // Plasma emptied it, not a person: going back to the hotkey it had sets that one again.
    if(!hasActiveKey(actualKeys)&&lastApplied_.remove(action)){lastAppliedWire_.remove(action);saveState();}
    status_[action]=QJsonObject{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},{"actual",actualArray(actualKeys)},{"bound",false},{"state","shortcut_conflict"}};
    emit changed();connectComponent(generation);
    if(complete)complete({"shortcut_conflict",putgd::strings::platform::failure::hotkey_restore_failed(),{}});
   };
   // Plasma 6.6 replaces a rejected key with an empty sequence, clearing the prior working binding.
   // Put the previous active desktop binding back before reporting change_failed.
   if(!hasActiveKey(actual)&&hasActiveKey(priorActual)){
    auto* rollback=new QDBusPendingCallWatcher(call("setShortcutKeys",{actionId(action),QVariant::fromValue(priorActual),uint(6)}),this);
    connect(rollback,&QDBusPendingCallWatcher::finished,this,[rollback,stale,reportKept,reportConflict,complete]{
     QDBusPendingReply<QList<KdeKeySequence>> reply=*rollback;rollback->deleteLater();
     if(stale()){if(complete)complete({"shortcut_recording_interrupted",putgd::strings::platform::kde_shortcuts::hotkey_configuration_changed(),{}});return;}
     if(!reply.isError()&&hasActiveKey(reply.value()))reportKept(reply.value());
     else reportConflict({});
    });
    return;
   }
   if(hasActiveKey(actual)&&(isRestore||hadPriorActive)){reportKept(actual);return;}
   reportConflict(actual);
  });
 };
 // Preserve keys the user changed or removed in System Settings across recording and restarts.
 const bool checkDesktop=!forceWrite&&(desktopChanged_.contains(action)||(lastApplied_.contains(action)&&lastApplied_.value(action)==requested));
 auto* reg=new QDBusPendingCallWatcher(call("doRegister",{actionId(action)}),this);
 connect(reg,&QDBusPendingCallWatcher::finished,this,[this,reg,action,requested,seq,desired,generation,checkDesktop,isRestore,cachedPrior,stale,publishDesktop,applyWrite,complete]{
  QDBusPendingReply<> r=*reg;reg->deleteLater();
  if(stale()){if(complete)complete({"shortcut_recording_interrupted",putgd::strings::platform::kde_shortcuts::hotkey_configuration_changed(),{}});return;}
  if(r.isError()){
   status_[action]=QJsonObject{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},{"actual",QJsonArray{}},{"bound",false},{"state","shortcut_unavailable"}};
   emit changed();if(complete)complete({"shortcut_unavailable",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt(),{}});return;
  }
  if(isRestore&&!desired.isEmpty()){
   // Always obtain and verify live desktop keys before a destructive Restore setter (Sol B1).
   auto* snap=new QDBusPendingCallWatcher(call("shortcutKeys",{actionId(action)}),this);
   connect(snap,&QDBusPendingCallWatcher::finished,this,[this,snap,action,requested,seq,cachedPrior,stale,applyWrite,complete]{
    QDBusPendingReply<QList<KdeKeySequence>> existing=*snap;snap->deleteLater();
    if(stale()){if(complete)complete({"shortcut_recording_interrupted",putgd::strings::platform::kde_shortcuts::hotkey_configuration_changed(),{}});return;}
    if(existing.isError()){
     if(hasActiveKey(cachedPrior)){
      status_[action]=QJsonObject{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},
                                  {"actual",actualArray(cachedPrior)},{"bound",true},{"state","changed"},
                                  {"previous",previous_.value(action,lastApplied_.value(action,requested))},{"settings",putgd::strings::platform::kde_shortcuts::system_settings()}};
     }else{
      status_[action]=QJsonObject{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},{"actual",QJsonArray{}},{"bound",false},{"state","shortcut_unavailable"},{"error",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt()}};
     }
     emit changed();if(complete)complete({"shortcut_unavailable",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt(),{}});return;
    }
    applyWrite(existing.value());
   });
   return;
  }
  if(!checkDesktop){applyWrite(cachedPrior);return;}
  auto* query=new QDBusPendingCallWatcher(call("shortcutKeys",{actionId(action)}),this);
  connect(query,&QDBusPendingCallWatcher::finished,this,[this,query,action,requested,seq,desired,stale,publishDesktop,applyWrite,complete]{
   QDBusPendingReply<QList<KdeKeySequence>> existing=*query;query->deleteLater();
   if(stale()){if(complete)complete({"shortcut_recording_interrupted",putgd::strings::platform::kde_shortcuts::hotkey_configuration_changed(),{}});return;}
   if(existing.isError()){
    // Never overwrite System Settings changes or claim cached keys active when reconciliation fails.
    status_[action]=QJsonObject{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},{"actual",QJsonArray{}},{"bound",false},{"state","shortcut_unavailable"},{"error",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt()}};
    emit changed();if(complete)complete({"shortcut_unavailable",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt(),{}});return;
   }
   const auto desktopKeys=existing.value();
   if(sameKeys(desktopKeys,desired)||(!desktopChanged_.contains(action)&&lastAppliedWire_.contains(action)&&sameKeys(desktopKeys,lastAppliedWire_.value(action)))){applyWrite(desktopKeys);return;}
   if(!hasActiveKey(desktopKeys)){publishDesktop({});return;}
   auto* keep=new QDBusPendingCallWatcher(call("setShortcutKeys",{actionId(action),QVariant::fromValue(desktopKeys),uint(6)}),this);
   connect(keep,&QDBusPendingCallWatcher::finished,this,[this,keep,action,requested,seq,stale,publishDesktop,complete]{
    QDBusPendingReply<QList<KdeKeySequence>> reply=*keep;keep->deleteLater();
    if(stale()){if(complete)complete({"shortcut_recording_interrupted",putgd::strings::platform::kde_shortcuts::hotkey_configuration_changed(),{}});return;}
    if(reply.isError()){
     status_[action]=QJsonObject{{"requested",requested},{"effective",seq.toString(QKeySequence::PortableText)},{"layout",int(layout_)},{"actual",QJsonArray{}},{"bound",false},{"state","shortcut_unavailable"},{"error",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt()}};
     emit changed();if(complete)complete({"shortcut_unavailable",putgd::strings::platform::kde_shortcuts::kdes_global_shortcut_service_isnt(),{}});return;
    }
    publishDesktop(reply.value());
   });
  });
 });
}
void KdeShortcuts::connectComponent(quint64 generation){
 auto* pending=new QDBusPendingCallWatcher(call("getComponent",{component}),this);connect(pending,&QDBusPendingCallWatcher::finished,this,[this,pending,generation]{QDBusPendingReply<QDBusObjectPath> result=*pending;pending->deleteLater();if(generation!=generation_||result.isError())return;const auto next=result.value().path();if(next==componentPath_)return;
  if(!componentPath_.isEmpty())QDBusConnection::sessionBus().disconnect(service,componentPath_,"org.kde.kglobalaccel.Component","globalShortcutPressed",this,SLOT(pressed(QString,QString,qlonglong)));
  componentPath_=next;QDBusConnection::sessionBus().connect(service,next,"org.kde.kglobalaccel.Component","globalShortcutPressed",this,SLOT(pressed(QString,QString,qlonglong)));
 });
}
void KdeShortcuts::pressed(const QString& c,const QString& action,qlonglong){if(!recording_&&c==component&&requested_.contains(action)&&status_.value(action).toObject().value("bound").toBool())emit activated(action);}
void KdeShortcuts::shortcutsChanged(const QStringList& id,const QList<KdeKeySequence>& keys){
 if(recording_||id.size()<2||id[0]!=component||!requested_.contains(id[1]))return;
 const auto action=id[1];
 const auto expected=effective_.value(action);
 const auto desired=expected.isEmpty()?QList<KdeKeySequence>{}:QList<KdeKeySequence>{wire(expected)};
 const bool matches=sameKeys(keys,desired);
 auto item=status_.value(action).toObject();
 item["actual"]=actualArray(keys);
 if(matches){
  desktopChanged_.remove(action);previous_.remove(action);desktopActual_.remove(action);
  lastApplied_[action]=requested_.value(action);saveState();
  item.remove("previous");item.remove("settings");
  item["bound"]=!desired.isEmpty();
  item["state"]=desired.isEmpty()?QStringLiteral("unbound"):QStringLiteral("bound");
 }else if(!hasActiveKey(keys)){
  const auto prev=previous_.contains(action)?previous_.value(action):lastApplied_.value(action,requested_.value(action));
  if(prev.isEmpty()){
   desktopChanged_.remove(action);previous_.remove(action);desktopActual_.remove(action);saveState();
   item.remove("previous");item.remove("settings");item["bound"]=false;item["state"]=QStringLiteral("unbound");
  }else{
   desktopChanged_.insert(action);previous_[action]=prev;desktopActual_[action]={};saveState();
   item["previous"]=prev;item["settings"]=putgd::strings::platform::kde_shortcuts::system_settings();
   item["bound"]=false;item["state"]=QStringLiteral("removed");
  }
 }else{
  const auto prev=previous_.contains(action)?previous_.value(action):lastApplied_.value(action,requested_.value(action));
  desktopChanged_.insert(action);previous_[action]=prev;desktopActual_[action]=keys;saveState();
  item["previous"]=prev;item["settings"]=putgd::strings::platform::kde_shortcuts::system_settings();
  item["bound"]=true;item["state"]=QStringLiteral("changed");
 }
 status_[action]=item;emit changed();
}
}
