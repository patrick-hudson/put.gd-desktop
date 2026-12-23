#include "LabwcSession.h"
#include "LabwcBridgeBackend.h"
#include "core/HostEnvironment.h"
#include "core/Settings.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QKeySequence>
#include <QProcess>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <xkbcommon/xkbcommon.h>
#include <algorithm>
#include <optional>
#include <unistd.h>
#include "putgd/strings/platform.h"

namespace putgd {
namespace {
const QString schema=QStringLiteral("org.buddiesofbudgie.settings-daemon.plugins.media-keys");
const QString entrySchema=QStringLiteral("org.buddiesofbudgie.settings-daemon.plugins.media-keys.custom-keybinding");
const QString basePath=QStringLiteral("/org/buddiesofbudgie/settings-daemon/plugins/media-keys/custom-keybindings/");
const QString ownPrefix=QStringLiteral("customputgd");
constexpr qint64 maximumRcBytes=4*1024*1024;
constexpr int gsettingsTimeoutMs=5000;
// The bridge starts 10 s after login and rewrites rc.xml within ~120 ms.
constexpr int patienceMs=30000;
const QHash<QString,QString> labels{{"region",putgd::strings::platform::labwc_bridge_backend::region_capture()},{"window",putgd::strings::platform::labwc_bridge_backend::window_capture()},{"desktop",putgd::strings::platform::labwc_bridge_backend::desktop_capture()},{"monitor",putgd::strings::platform::labwc_bridge_backend::monitor_capture()},{"repeat",putgd::strings::platform::labwc_bridge_backend::repeat_last_region()},{"edit",putgd::strings::platform::labwc_bridge_backend::region_capture_edit()},{"scroll",putgd::strings::platform::labwc_bridge_backend::capture_scrolling_region()},{"scrolledit",putgd::strings::platform::labwc_bridge_backend::scrolling_region_capture_edit()},{"text",putgd::strings::platform::labwc_bridge_backend::copy_text_from_region()},{"copyimage",putgd::strings::platform::labwc_bridge_backend::copy_image_from_region()},{"record",putgd::strings::platform::labwc_bridge_backend::record_screen()},{"clipboard",putgd::strings::platform::labwc_bridge_backend::upload_clipboard()},{"regionencrypted",putgd::strings::platform::labwc_bridge_backend::capture_region_encrypted()},{"uploadfiles",putgd::strings::platform::labwc_bridge_backend::upload_files()},{"uploadencrypted",putgd::strings::platform::labwc_bridge_backend::upload_encrypted_files()},{"album",putgd::strings::platform::labwc_bridge_backend::make_an_album()},{"shorten",Settings::actionLabel(Settings::shortenActionName())},{"albumimages",putgd::strings::platform::labwc_bridge_backend::make_an_album_from_images()}};
// Qt key names whose GTK keysym name differs.
const QHash<int,QString> namedKeys{{Qt::Key_Print,"Print"},{Qt::Key_Escape,"Escape"},{Qt::Key_Tab,"Tab"},{Qt::Key_Backspace,"BackSpace"},
 {Qt::Key_Return,"Return"},{Qt::Key_Enter,"KP_Enter"},{Qt::Key_Insert,"Insert"},{Qt::Key_Delete,"Delete"},{Qt::Key_Pause,"Pause"},
 {Qt::Key_Home,"Home"},{Qt::Key_End,"End"},{Qt::Key_Left,"Left"},{Qt::Key_Up,"Up"},{Qt::Key_Right,"Right"},{Qt::Key_Down,"Down"},
 {Qt::Key_PageUp,"Page_Up"},{Qt::Key_PageDown,"Page_Down"},{Qt::Key_Space,"space"},{Qt::Key_Menu,"Menu"},{Qt::Key_ScrollLock,"Scroll_Lock"}};
// The session's labwc: its --config-dir (startbudgielabwc passes
// $XDG_CONFIG_HOME/budgie-desktop/labwc) and the XDG_CONFIG_HOME it runs with,
// whose dconf database gsettings must read. A resident started with another
// XDG_CONFIG_HOME would otherwise read an empty database and drop the user's
// own custom keybindings when it rewrites the list.

bool validAction(const QString& action){static const QRegularExpression pattern("^[a-z]{1,32}$");return pattern.match(action).hasMatch();}
QString quoted(const QString& value){QString out=value;out.replace('\\',"\\\\").replace('\'',"\\'");return "'"+out+"'";}
}
QString LabwcBridgeBackend::trigger(const QString& action){
 return QStringLiteral("dbus-send --session --type=method_call --dest=org.putgd.App.Budgie /org/putgd/App org.putgd.App.Budgie.Trigger string:")+action;
}
QString LabwcBridgeBackend::pathFor(const QString& action){return basePath+ownPrefix+action+'/';}
QStringList LabwcBridgeBackend::parseStrv(const QString& text){
 QStringList out;static const QRegularExpression item("'((?:[^'\\\\]|\\\\.)*)'");
 for(auto it=item.globalMatch(text);it.hasNext();){auto value=it.next().captured(1);value.replace("\\'","'").replace("\\\\","\\");out.append(value);}
 return out;
}
QString LabwcBridgeBackend::strv(const QStringList& values){QStringList items;for(const auto& value:values)items.append(quoted(value));return values.isEmpty()?QStringLiteral("@as []"):"["+items.join(", ")+"]";}
QString LabwcBridgeBackend::gtkAccelerator(const QString& portable,QString* error){
 if(error)error->clear();
 const QKeySequence sequence=QKeySequence::fromString(portable,QKeySequence::PortableText);
 if(sequence.count()!=1){if(error)*error=putgd::strings::platform::labwc_bridge_backend::budgie_shortcuts_support_a_single();return {};}
 const auto combination=sequence[0];const int key=combination.key();const auto modifiers=combination.keyboardModifiers();
 QString name;
 if(key>=Qt::Key_F1&&key<=Qt::Key_F35)name=QStringLiteral("F%1").arg(key-Qt::Key_F1+1);
 else if(namedKeys.contains(key))name=namedKeys.value(key);
 else if(key>0x20&&key<0x7f){
  // Qt names printable keys by their unshifted upper-case character.
  const auto symbol=xkb_utf32_to_keysym(uint32_t(QChar(key).toLower().unicode()));char buffer[64]={};
  if(symbol!=XKB_KEY_NoSymbol&&xkb_keysym_get_name(symbol,buffer,sizeof buffer)>0)name=QString::fromLatin1(buffer);
 }
 if(name.isEmpty()){if(error)*error=putgd::strings::platform::labwc_bridge_backend::key_has_no_budgie_shortcut();return {};}
 QString out;
 if(modifiers&Qt::ControlModifier)out+="<Control>";
 if(modifiers&Qt::AltModifier)out+="<Alt>";
 if(modifiers&Qt::ShiftModifier)out+="<Shift>";
 if(modifiers&Qt::MetaModifier)out+="<Super>";
 return out+name;
}
QString LabwcBridgeBackend::labwcKey(const QString& gtk){
 // The bridge's own translation (labwc_bridge/keybinds/accel.py), for the keys put.gd writes.
 QString out=gtk;
 for(const auto& [from,to]:std::initializer_list<std::pair<const char*,const char*>>{{"<Alt>","A-"},{"<Super>","W-"},{"<Control>","C-"},{"<Primary>","C-"},{"<Ctrl>","C-"},{"<Shift>","S-"}})out.replace(QString::fromLatin1(from),QString::fromLatin1(to));
 const auto split=out.lastIndexOf('-');
 const auto key=split<0?out:out.mid(split+1);
 if(key.size()==1)out=(split<0?QString():out.left(split+1))+key.toLower();
 return out;
}
QString LabwcBridgeBackend::normalizedLabwcKey(const QString& labwc){
 const auto parts=labwc.split('-');if(parts.isEmpty()||parts.last().isEmpty())return {};
 QStringList modifiers;
 for(qsizetype i=0;i+1<parts.size();++i){
  const auto m=parts[i].toUpper();
  // labwc: S Shift, C Control, A Alt, W Super, M Meta, H Hyper; Mod1..Mod5 alias them.
  const QString canonical=m=="MOD1"?"A":m=="MOD4"?"W":m;
  if(!modifiers.contains(canonical))modifiers.append(canonical);
 }
 std::sort(modifiers.begin(),modifiers.end());
 const auto symbol=xkb_keysym_from_name(parts.last().toUtf8().constData(),XKB_KEYSYM_CASE_INSENSITIVE);
 QString key=parts.last().toLower();
 if(symbol!=XKB_KEY_NoSymbol){char buffer[64]={};if(xkb_keysym_get_name(xkb_keysym_to_lower(symbol),buffer,sizeof buffer)>0)key=QString::fromLatin1(buffer).toLower();}
 return modifiers.join('-')+(modifiers.isEmpty()?"":"-")+key;
}
namespace {
// rc.xml key back to Qt portable text, so Settings compares like with like.
QString portableFromLabwc(const QString& labwc){
 const auto parts=labwc.split('-');if(parts.isEmpty())return labwc;
 QStringList out;
 for(qsizetype i=0;i+1<parts.size();++i){const auto m=parts[i].toUpper();if(m=="C")out<<"Ctrl";else if(m=="A"||m=="MOD1")out<<"Alt";else if(m=="S")out<<"Shift";else if(m=="W"||m=="MOD4")out<<"Meta";else out<<parts[i];}
 const auto keyName=parts.last();QString key=keyName;
 for(auto it=namedKeys.cbegin();it!=namedKeys.cend();++it)if(it.value().compare(keyName,Qt::CaseInsensitive)==0)key=QKeySequence(it.key()).toString(QKeySequence::PortableText);
 if(key==keyName){
  const auto symbol=xkb_keysym_from_name(keyName.toUtf8().constData(),XKB_KEYSYM_CASE_INSENSITIVE);const auto code=xkb_keysym_to_utf32(symbol);
  if(code>0x20&&code<0x7f)key=QString(QChar(char16_t(code))).toUpper();
 }
 // Qt's order: Ctrl, Alt, Shift, Meta.
 QStringList ordered;for(const char* m:{"Ctrl","Alt","Shift","Meta"})if(out.contains(QString::fromLatin1(m)))ordered<<QString::fromLatin1(m);
 for(const auto& m:std::as_const(out))if(!ordered.contains(m))ordered<<m;
 ordered<<key;return ordered.join('+');
}
}
QList<LabwcBridgeBackend::Keybind> LabwcBridgeBackend::readKeybinds(const QString& path,QString* error){
 if(error)error->clear();QList<Keybind> out;QFile file(path);
 if(!file.open(QIODevice::ReadOnly)){if(error)*error=putgd::strings::platform::labwc_bridge_backend::cannot_read(path);return out;}
 if(file.size()>maximumRcBytes){if(error)*error=putgd::strings::platform::labwc_bridge_backend::rc_xml_is_larger_than();return out;}
 QXmlStreamReader xml(&file);Keybind* current=nullptr;int depth=0,keybindDepth=-1;
 while(!xml.atEnd()){
  const auto token=xml.readNext();
  if(token==QXmlStreamReader::StartElement){
   ++depth;
   if(xml.name()==QLatin1String("keybind")){out.append(Keybind{xml.attributes().value("key").toString(),xml.attributes().value("bridge").toString(),{}});current=&out.last();keybindDepth=depth;}
   else if(current&&xml.name()==QLatin1String("action")&&current->command.isEmpty())current->command=xml.attributes().value("command").toString();
  }else if(token==QXmlStreamReader::EndElement){if(depth==keybindDepth){current=nullptr;keybindDepth=-1;}--depth;}
 }
 if(xml.hasError()){if(error)*error=putgd::strings::platform::labwc_bridge_backend::rc_not_well_formed(xml.errorString());out.clear();}
 return out;
}
void LabwcBridgeBackend::probe(std::function<void(bool,QString)> reply,QString configDirectory){
 auto environment=host::environment();QString rc;
 const auto session=configDirectory.isEmpty()?runningLabwc():std::nullopt;
 if(session&&!session->configDir.isEmpty())rc=session->configDir+"/rc.xml";
 if(session&&!session->xdgConfigHome.isEmpty())environment.insert("XDG_CONFIG_HOME",session->xdgConfigHome);
 if(configDirectory.isEmpty())configDirectory=session&&!session->xdgConfigHome.isEmpty()?session->xdgConfigHome:qEnvironmentVariable("XDG_CONFIG_HOME",QDir::homePath()+"/.config");
 if(rc.isEmpty())rc=configDirectory+"/budgie-desktop/labwc/rc.xml";
 auto* process=new QProcess;process->setProcessEnvironment(environment);process->setProgram("gsettings");
 process->setArguments({"get",schema,"custom-keybindings"});
 // A gsettings that blocks (dconf or the bus not answering) must not leave the backend choice waiting.
 auto timedOut=std::make_shared<bool>(false);auto* deadline=new QTimer(process);deadline->setSingleShot(true);
 QObject::connect(deadline,&QTimer::timeout,process,[process,timedOut]{*timedOut=true;process->kill();});deadline->start(gsettingsTimeoutMs);
 QObject::connect(process,&QProcess::finished,process,[process,rc,reply,timedOut](int code,QProcess::ExitStatus status){
  process->deleteLater();
  if(*timedOut){reply(false,putgd::strings::platform::labwc_bridge_backend::gsettings_timed_out(gsettingsTimeoutMs/1000));return;}
  if(status!=QProcess::NormalExit||code!=0){reply(false,putgd::strings::platform::labwc_bridge_backend::media_keys_schema_missing());return;}
  if(!QFileInfo::exists(rc)){reply(false,putgd::strings::platform::labwc_bridge_backend::config_missing(rc));return;}
  reply(true,{});
 });
 QObject::connect(process,&QProcess::errorOccurred,process,[process,reply](QProcess::ProcessError error){if(error==QProcess::FailedToStart){process->deleteLater();reply(false,putgd::strings::platform::failure::gsettings_missing());}});
 process->start();
}
LabwcBridgeBackend::LabwcBridgeBackend(QObject* parent,QString configDirectory):ShortcutBackend(parent),configDirectory_(std::move(configDirectory)){
 environment_=host::environment();
 const auto session=configDirectory_.isEmpty()?runningLabwc():std::nullopt;
 if(configDirectory_.isEmpty())configDirectory_=session&&!session->xdgConfigHome.isEmpty()?session->xdgConfigHome:qEnvironmentVariable("XDG_CONFIG_HOME",QDir::homePath()+"/.config");
 rcPath_=session&&!session->configDir.isEmpty()?session->configDir+"/rc.xml":configDirectory_+"/budgie-desktop/labwc/rc.xml";
 // gsettings reads the session's dconf database, wherever this process's own config lives.
 environment_.insert("XDG_CONFIG_HOME",configDirectory_);
 available_=QFileInfo::exists(rcPath_);if(!available_)lastError_=putgd::strings::platform::labwc_bridge_backend::config_missing(rcPath_);
 // The bridge replaces rc.xml, so watch its directory as well as the file.
 watcher_.addPath(QFileInfo(rcPath_).absolutePath());if(available_)watcher_.addPath(rcPath_);
 connect(&watcher_,&QFileSystemWatcher::directoryChanged,this,[this]{if(!watcher_.files().contains(rcPath_)&&QFileInfo::exists(rcPath_))watcher_.addPath(rcPath_);reread();});
 connect(&watcher_,&QFileSystemWatcher::fileChanged,this,[this]{if(!watcher_.files().contains(rcPath_)&&QFileInfo::exists(rcPath_))watcher_.addPath(rcPath_);reread();});
 poll_.setInterval(500);connect(&poll_,&QTimer::timeout,this,[this]{reread();});
 patience_.setSingleShot(true);connect(&patience_,&QTimer::timeout,this,[this]{
  poll_.stop();
  for(const auto& a:pending_.values())finishActionOp(a,pendingWriteGen_.value(a),{"shortcut_unavailable",putgd::strings::platform::labwc_bridge_backend::budgies_labwc_bridge_hasnt_applied(),{}});
  for(auto it=pendingClearGen_.begin();it!=pendingClearGen_.end();){
   const auto a=it.key();const auto gen=it.value();it=pendingClearGen_.erase(it);
   finishActionOp(a,gen,{"shortcut_unavailable",putgd::strings::platform::labwc_bridge_backend::budgies_labwc_bridge_hasnt_removed(),{}});
  }
  report();
 });
 reread();
}
LabwcBridgeBackend::~LabwcBridgeBackend(){if(process_){process_->disconnect(this);process_->kill();process_->waitForFinished(1000);delete process_;}}
void LabwcBridgeBackend::run(QStringList arguments,std::function<void(int,QString)> done){jobs_.enqueue({std::move(arguments),std::move(done)});if(!process_)next();}
void LabwcBridgeBackend::next(){
 if(process_||jobs_.isEmpty())return;
 auto job=jobs_.dequeue();process_=new QProcess(this);process_->setProcessEnvironment(environment_);process_->setProgram("gsettings");process_->setArguments(job.arguments);
 auto* timer=new QTimer(process_);timer->setSingleShot(true);connect(timer,&QTimer::timeout,process_,[this]{if(process_)process_->kill();});timer->start(gsettingsTimeoutMs);
 auto finish=[this,done=std::move(job.done)](int code){auto* process=process_;process_=nullptr;const auto out=QString::fromUtf8(process->readAllStandardOutput()).trimmed();const auto err=QString::fromUtf8(process->readAllStandardError()).trimmed();process->deleteLater();if(code!=0&&!err.isEmpty())lastError_=err.left(300);if(done)done(code,out);next();};
 connect(process_,&QProcess::finished,this,[finish](int code,QProcess::ExitStatus status){finish(status==QProcess::NormalExit?code:-1);});
 connect(process_,&QProcess::errorOccurred,this,[this,finish](QProcess::ProcessError error){if(error==QProcess::FailedToStart){lastError_=putgd::strings::platform::labwc_bridge_backend::gsettings_could_not_start();finish(-1);}});
 process_->start();
}
quint64 LabwcBridgeBackend::bumpActionGen(const QString& action){
 const quint64 gen=++opGen_;
 actionGen_[action]=gen;
 pendingWriteGen_.remove(action);
 pendingClearGen_.remove(action);
 if(pendingOps_.contains(action)){
  auto op=pendingOps_.take(action);
  if(op.reply)op.reply({"shortcut_recording_interrupted",putgd::strings::platform::labwc_bridge_backend::replaced_by_a_newer_request(),{}});
 }
 return gen;
}
void LabwcBridgeBackend::finishActionOp(const QString& action,quint64 gen,const Error& error){
 auto it=pendingOps_.find(action);
 if(it==pendingOps_.end()||it->gen!=gen)return;
 auto reply=std::move(it->reply);
 pendingOps_.erase(it);
 if(reply)reply(error);
}
void LabwcBridgeBackend::bind(const QHash<QString,QString>& desired){
 for(auto it=desired.cbegin();it!=desired.cend();++it){
  if(requested_.contains(it.key())&&requested_.value(it.key())!=it.value()){
   bumpActionGen(it.key());
   desktopChanged_.remove(it.key());commandEdited_.remove(it.key());previous_.remove(it.key());desktopKey_.remove(it.key());settled_.remove(it.key());restoring_.remove(it.key());restoreFailedKey_.remove(it.key());pausedDesktopKeys_.remove(it.key());resumedDesktopBatchOk_.remove(it.key());
  }
 }
 for(const auto& oldKey:requested_.keys())if(!desired.contains(oldKey))bumpActionGen(oldKey);
 requested_.clear();for(auto it=desired.cbegin();it!=desired.cend();++it)if(validAction(it.key()))requested_.insert(it.key(),it.value());
 if(paused_){report();return;}
 apply();
}
void LabwcBridgeBackend::rebind(){
 if(paused_){report();return;}
 apply();
}
void LabwcBridgeBackend::restoreShortcut(const QString& action,std::function<void(Error)> reply){
 if(!validAction(action)||!requested_.contains(action)){if(reply)reply({"invalid_request",putgd::strings::platform::labwc_bridge_backend::unknown_hotkey_action(),{}});return;}
 if(paused_){if(reply)reply({"shortcut_recording_interrupted",putgd::strings::platform::failure::stop_before_restore(),{}});return;}
 const auto target=previous_.value(action,requested_.value(action));
 requested_[action]=target;
 // Keep desktopKey_/previous_ until apply() confirms there is no conflict, so a conflicting Restore preserves the live desktop entry.
 restoreFailedKey_.remove(action);pausedDesktopKeys_.remove(action);resumedDesktopBatchOk_.remove(action);
 restoring_.insert(action);
 const auto gen=bumpActionGen(action);
 if(reply)pendingOps_.insert(action,{gen,false,std::move(reply)});
 apply();
}
void LabwcBridgeBackend::clearShortcut(const QString& action,std::function<void(Error)> reply){
 if(!validAction(action)||!requested_.contains(action)){if(reply)reply({"invalid_request",putgd::strings::platform::labwc_bridge_backend::unknown_hotkey_action(),{}});return;}
 if(paused_){if(reply)reply({"shortcut_recording_interrupted",putgd::strings::platform::failure::stop_before_clear(),{}});return;}
 requested_[action]=QString{};
 desktopChanged_.remove(action);commandEdited_.remove(action);previous_.remove(action);desktopKey_.remove(action);settled_.remove(action);restoring_.remove(action);restoreFailedKey_.remove(action);pausedDesktopKeys_.remove(action);resumedDesktopBatchOk_.remove(action);
 pending_.remove(action);
 const auto gen=bumpActionGen(action);
 if(reply)pendingOps_.insert(action,{gen,true,std::move(reply)});
 apply();
}
void LabwcBridgeBackend::reconcileRc(){
 QString error;keybinds_=readKeybinds(rcPath_,&error);rcError_=error;
 if(!rcError_.isEmpty()||paused_)return;
 for(auto it=requested_.cbegin();it!=requested_.cend();++it){
  const auto& action=it.key();
  if(pending_.contains(action)||pendingClearGen_.contains(action)||invalid_.contains(action)||restoring_.contains(action)||pausedDesktopKeys_.contains(action))continue;
  // Reconcile live preserved entries independently of whether the requested key currently conflicts (Sol R2-1).
  if(!settled_.contains(action)&&!desktopChanged_.contains(action)&&!restoreFailedKey_.contains(action))continue;
  std::optional<Keybind> found;
  for(const auto& keybind:keybinds_)if(keybind.bridge==ownPrefix+action){found=keybind;break;}
  const auto prev=previous_.contains(action)?previous_.value(action):lastApplied_.value(action,it.value());
  if(!found||found->key.isEmpty()||found->key==QLatin1String("undefined")){
   desktopChanged_.insert(action);commandEdited_.remove(action);desktopKey_.remove(action);restoreFailedKey_.remove(action);conflicts_.remove(action);previous_[action]=prev;
  }else if(found->command!=trigger(action)){
   desktopChanged_.insert(action);commandEdited_.insert(action);desktopKey_.remove(action);restoreFailedKey_.remove(action);conflicts_.remove(action);previous_[action]=prev;
  }else{
   const auto foundNorm=normalizedLabwcKey(found->key);
   const auto wantedGtk=it.value().isEmpty()?QString{}:gtkAccelerator(it.value());
   const auto wantedNorm=wantedGtk.isEmpty()?normalizedLabwcKey(written_.value(action)):normalizedLabwcKey(labwcKey(wantedGtk));
   std::optional<Keybind> foundOwner;
   for(const auto& keybind:keybinds_)if(keybind.bridge!=ownPrefix+action&&normalizedLabwcKey(keybind.key)==foundNorm){foundOwner=keybind;break;}
   const bool foundHeldByOther=foundOwner.has_value();
   const bool movedInControlCenter=desktopKey_.contains(action)&&foundNorm!=normalizedLabwcKey(desktopKey_.value(action));
   if(movedInControlCenter)restoreFailedKey_.remove(action);
   if(foundHeldByOther){
    conflicts_.insert(action,QJsonObject{{"key",foundOwner->key},{"owner",foundOwner->bridge.isEmpty()?QStringLiteral("rc.xml"):foundOwner->bridge},{"command",foundOwner->command.left(200)}});
   }else if(!restoreFailedKey_.contains(action)){
    conflicts_.remove(action);
   }
   if(foundNorm!=wantedNorm){
    desktopChanged_.insert(action);commandEdited_.remove(action);desktopKey_[action]=found->key;previous_[action]=prev;
   }else if(!conflicts_.contains(action)&&!foundHeldByOther){
    desktopChanged_.remove(action);commandEdited_.remove(action);desktopKey_.remove(action);previous_.remove(action);restoreFailedKey_.remove(action);
   }else{
    desktopChanged_.insert(action);commandEdited_.remove(action);desktopKey_[action]=found->key;previous_[action]=prev;
   }
  }
 }
}
void LabwcBridgeBackend::apply(){
 // Paused: nothing is written; resuming applies the latest request.
 if(paused_){reapply_=false;report();return;}
 if(applying_){reapply_=true;return;}
 available_=QFileInfo::exists(rcPath_);
 if(!available_){
  lastError_=putgd::strings::platform::labwc_bridge_backend::config_missing(rcPath_);
  for(const auto& a:pendingOps_.keys())finishActionOp(a,pendingOps_.value(a).gen,{"shortcut_unavailable",lastError_,{}});
  restoring_.clear();report();return;
 }
 // Reconcile external rc.xml edits BEFORE entering applying_ and building the write plan (Sol B5).
 reconcileRc();
 applying_=true;reapply_=false;
 conflicts_.clear();invalid_.clear();
 run({"get",schema,"custom-keybindings"},[this](int code,QString out){
  if(code!=0){
   available_=false;applying_=false;
   for(const auto& a:pendingOps_.keys())finishActionOp(a,pendingOps_.value(a).gen,{"shortcut_unavailable",lastError_.isEmpty()?putgd::strings::platform::labwc_bridge_backend::budgies_shortcut_bridge_did_not():lastError_,{}});
   restoring_.clear();report();return;
  }
  // A pause acknowledged while this read was queued wins: no key may reach rc.xml while recording.
  if(paused_){applying_=false;reapply_=false;report();return;}
  const auto current=parseStrv(out);QStringList others;for(const auto& path:current)if(!path.startsWith(basePath+ownPrefix))others.append(path);
  QStringList ours;QStringList removed;
  for(const auto& path:current)if(path.startsWith(basePath+ownPrefix))removed.append(path);
  auto actions=requested_.keys();std::sort(actions.begin(),actions.end());
  auto batchError=std::make_shared<bool>(false);
  auto trackWrite=[batchError](int writeCode,QString){if(writeCode!=0)*batchError=true;};
  QList<QPair<QString,quint64>> writtenNow;
  QList<QPair<QString,quint64>> clearedNow;
  QStringList resumedDesktopNow;
  for(const auto& action:std::as_const(actions)){
   const auto requested=requested_.value(action);const auto path=pathFor(action);
   const auto gen=actionGen_.value(action);
   const bool isRestore=restoring_.contains(action);
   // Respect keys the user changed or removed in Budgie Control Center unless explicitly restoring them.
   if(!isRestore&&desktopChanged_.contains(action)){
    if(pausedDesktopKeys_.contains(action)){
     removed.removeAll(path);ours.append(path);
     // Restore a paused desktop-owned binding using its retained key (or a newer non-empty rc.xml key),
     // retaining pausedDesktopKeys_ until both the write batch succeeds AND rc.xml reflects it.
     QString liveKey=pausedDesktopKeys_.value(action);
     for(const auto& keybind:keybinds_)if(keybind.bridge==ownPrefix+action&&keybind.command==trigger(action)&&!keybind.key.isEmpty()&&keybind.key!="undefined"){liveKey=keybind.key;break;}
     desktopKey_[action]=liveKey;
     if(!resumedDesktopBatchOk_.contains(action)){
      const auto gtk=gtkAccelerator(portableFromLabwc(liveKey));
      if(!gtk.isEmpty()){const auto entry=entrySchema+':'+path;run({"set",entry,"binding",quoted(gtk)},trackWrite);resumedDesktopNow.append(action);}
     }
    }else if(!desktopKey_.value(action).isEmpty()){
     removed.removeAll(path);ours.append(path);
    }else if(commandEdited_.contains(action)&&current.contains(path)){
     removed.removeAll(path);ours.append(path);
    }
    continue;
   }
   pausedDesktopKeys_.remove(action);resumedDesktopBatchOk_.remove(action);
   if(requested.isEmpty()){written_.remove(action);pending_.remove(action);pendingWriteGen_.remove(action);settled_.remove(action);restoring_.remove(action);clearedNow.append({action,gen});continue;}
   QString error;const auto gtk=gtkAccelerator(requested,&error);
   if(gtk.isEmpty()){
    invalid_.insert(action,error);written_.remove(action);pending_.remove(action);pendingWriteGen_.remove(action);restoring_.remove(action);
    finishActionOp(action,gen,{"shortcut_invalid",error,{}});continue;
   }
   // The bridge never checks conflicts; Budgie's own Print keys must survive.
   const auto wanted=normalizedLabwcKey(labwcKey(gtk));
   std::optional<Keybind> owner;for(const auto& keybind:keybinds_)if(keybind.bridge!=ownPrefix+action&&normalizedLabwcKey(keybind.key)==wanted){owner=keybind;break;}
   if(owner){
    conflicts_.insert(action,QJsonObject{{"key",owner->key},{"owner",owner->bridge.isEmpty()?QStringLiteral("rc.xml"):owner->bridge},{"command",owner->command.left(200)}});
    // Preserve an existing desktop-assigned entry (including a command-edited entry) on a conflicting Restore instead of deleting it.
    std::optional<Keybind> liveOwn,liveAny;
    for(const auto& keybind:keybinds_)if(keybind.bridge==ownPrefix+action&&!keybind.key.isEmpty()&&keybind.key!="undefined"){
     liveAny=keybind;
     if(keybind.command==trigger(action)){liveOwn=keybind;break;}
    }
    if(isRestore&&liveOwn){
     removed.removeAll(path);ours.append(path);
     desktopChanged_.insert(action);desktopKey_[action]=liveOwn->key;restoreFailedKey_[action]=owner->key;
    }else if(isRestore&&liveAny&&current.contains(path)){
     removed.removeAll(path);ours.append(path);
     desktopChanged_.insert(action);commandEdited_.insert(action);desktopKey_.remove(action);restoreFailedKey_.remove(action);
     written_.remove(action);pending_.remove(action);pendingWriteGen_.remove(action);
    }else{
     written_.remove(action);pending_.remove(action);pendingWriteGen_.remove(action);
    }
    restoring_.remove(action);
    finishActionOp(action,gen,{"shortcut_conflict",putgd::strings::platform::failure::shortcut_conflict(),{}});
    continue;
   }
   desktopChanged_.remove(action);commandEdited_.remove(action);desktopKey_.remove(action);restoreFailedKey_.remove(action);settled_.remove(action);
   removed.removeAll(path);ours.append(path);
   const auto entry=entrySchema+':'+path;
   const auto label=labels.value(action,Settings::actionLabel(action));
   run({"set",entry,"name",quoted(putgd::strings::platform::labwc_bridge_backend::bind_name(label.isEmpty()?action:label))},trackWrite);
   run({"set",entry,"command",quoted(trigger(action))},trackWrite);
   run({"set",entry,"binding",quoted(gtk)},trackWrite);
   written_.insert(action,labwcKey(gtk));pending_.insert(action);pendingWriteGen_.remove(action);writtenNow.append({action,gen});
  }
  // Removal clears binding and command, drops the path, then resets the keys.
  for(const auto& path:removed){const auto entry=entrySchema+':'+path;run({"set",entry,"binding","''"},trackWrite);run({"set",entry,"command","''"},trackWrite);}
  run({"set",schema,"custom-keybindings",strv(others+ours)},trackWrite);
  for(const auto& path:removed)run({"reset-recursively",entrySchema+':'+path},trackWrite);
  run({"get",schema,"custom-keybindings"},[this,writtenNow,clearedNow,resumedDesktopNow,batchError](int code,QString out){
   applying_=false;
   const auto actualPaths=parseStrv(out);
   if(code==0&&!*batchError){
    for(const auto& a:resumedDesktopNow)if(actualPaths.contains(pathFor(a)))resumedDesktopBatchOk_.insert(a);
   }
   // Verify intermediate writes and custom-keybindings contents before allowing Restore/Set to settle on rc.xml (Sol R2-2).
   for(const auto& pair:writtenNow){
    const auto& a=pair.first;const auto gen=pair.second;
    if(actionGen_.value(a)!=gen)continue;
    if(code!=0||*batchError||!actualPaths.contains(pathFor(a))){
     pending_.remove(a);pendingWriteGen_.remove(a);restoring_.remove(a);settled_.insert(a);
     finishActionOp(a,gen,{"shortcut_unavailable",putgd::strings::platform::labwc_bridge_backend::budgie_did_not_accept_updating(),{}});
    }else{
     pendingWriteGen_[a]=gen;
    }
   }
   // Verify intermediate writes, final custom-keybindings contents, and live rc.xml disappearance before resolving Clear (Sol B2 / R2-2).
   for(const auto& pair:clearedNow){
    const auto& a=pair.first;const auto gen=pair.second;
    if(actionGen_.value(a)!=gen)continue;
    if(code!=0||*batchError||actualPaths.contains(pathFor(a))){
     pendingClearGen_.remove(a);
     finishActionOp(a,gen,{"shortcut_unavailable",putgd::strings::platform::labwc_bridge_backend::budgie_did_not_accept_clearing(),{}});
    }else{
     pendingClearGen_[a]=gen;
    }
   }
   if(!pending_.isEmpty()||!pendingClearGen_.isEmpty()||!conflicts_.isEmpty()){poll_.start();patience_.start(patienceMs);}
   reread();if(reapply_)apply();
  });
 });
 report();
}
void LabwcBridgeBackend::reread(){
 QString error;keybinds_=readKeybinds(rcPath_,&error);rcError_=error;
 // A conflict lasts only while its owner still holds the key (another put.gd action that moved, or
 // a binding changed in Control Center); once the key is free this action is written.
 // An unreadable rc.xml says nothing about the owner: keep the conflict until a read succeeds.
 bool freed=false;
 if(rcError_.isEmpty())for(auto it=conflicts_.begin();it!=conflicts_.end();){
  const auto key=normalizedLabwcKey(it.value()["key"].toString());const auto self=ownPrefix+it.key();bool held=false;
  for(const auto& keybind:keybinds_)if(keybind.bridge!=self&&normalizedLabwcKey(keybind.key)==key)held=true;
  if(held)++it;else{restoreFailedKey_.remove(it.key());it=conflicts_.erase(it);freed=true;}
 }
 // During an apply the freed key is written by the re-apply that apply's last step runs.
 if(freed&&!paused_){if(applying_)reapply_=true;else QTimer::singleShot(0,this,[this]{apply();});}
 for(auto it=pending_.begin();it!=pending_.end();){
  const auto action=*it;
  if(!pendingWriteGen_.contains(action)){++it;continue;}
  bool found=false;
  for(const auto& keybind:keybinds_)if(keybind.bridge==ownPrefix+action&&keybind.command==trigger(action)&&normalizedLabwcKey(keybind.key)==normalizedLabwcKey(written_.value(action)))found=true;
  if(found){
   it=pending_.erase(it);
   const auto gen=pendingWriteGen_.take(action);
   if(gen==actionGen_.value(action)){
    // Paused, the key goes away again right after this.
    if(!paused_)settled_.insert(action);
    lastApplied_[action]=requested_.value(action);
    desktopChanged_.remove(action);commandEdited_.remove(action);previous_.remove(action);desktopKey_.remove(action);restoring_.remove(action);restoreFailedKey_.remove(action);
    finishActionOp(action,gen,{});
   }
  }else ++it;
 }
 if(rcError_.isEmpty())for(auto it=pendingClearGen_.begin();it!=pendingClearGen_.end();){
  const auto action=it.key();const auto gen=it.value();
  if(gen!=actionGen_.value(action)){it=pendingClearGen_.erase(it);continue;}
  bool stillPresent=false;
  for(const auto& keybind:keybinds_)if(keybind.bridge==ownPrefix+action&&!keybind.key.isEmpty()&&keybind.key!="undefined")stillPresent=true;
  if(!stillPresent){it=pendingClearGen_.erase(it);finishActionOp(action,gen,{});}else ++it;
 }
 // Clear paused-desktop retention only after the write batch succeeded AND rc.xml reflects the restored binding.
 if(rcError_.isEmpty()&&!paused_){
  for(auto it=pausedDesktopKeys_.begin();it!=pausedDesktopKeys_.end();){
   const auto& action=it.key();
   if(!resumedDesktopBatchOk_.contains(action)){++it;continue;}
   bool liveRestored=false;
   for(const auto& keybind:keybinds_)if(keybind.bridge==ownPrefix+action&&keybind.command==trigger(action)&&!keybind.key.isEmpty()&&keybind.key!="undefined"){liveRestored=true;break;}
   if(liveRestored){resumedDesktopBatchOk_.remove(action);it=pausedDesktopKeys_.erase(it);}else ++it;
  }
 }
 // Once our own write settled, watch rc.xml for edits made in Budgie Control Center.
 if(!applying_)reconcileRc();
 if(pending_.isEmpty()&&pendingClearGen_.isEmpty()){poll_.stop();patience_.stop();}
 report();
}
void LabwcBridgeBackend::report(){emit changed();}
QJsonObject LabwcBridgeBackend::status()const{
 QJsonObject out;
 for(auto it=requested_.cbegin();it!=requested_.cend();++it){
  const auto& action=it.key();const auto& requested=it.value();
  const auto effective=QKeySequence::fromString(requested,QKeySequence::PortableText).toString(QKeySequence::PortableText);
  QJsonObject entry{{"requested",requested},{"backend","labwc-bridge"},{"bound",false}};
  if(!requested.isEmpty())entry["effective"]=effective;
  QJsonArray actual;bool commandMatches=false;
  for(const auto& keybind:keybinds_)if(keybind.bridge==ownPrefix+action&&keybind.key!="undefined"){actual.append(portableFromLabwc(keybind.key));commandMatches=keybind.command==trigger(action);}
  entry["actual"]=actual;
  if(!available_){entry["state"]="shortcut_unavailable";entry["error"]=lastError_;}
  else if(paused_)entry["state"]="recording";
  else if(requested.isEmpty()&&!desktopChanged_.contains(action))entry["state"]=actual.isEmpty()?"unbound":"pending";
  else if(invalid_.contains(action)){entry["state"]="shortcut_invalid";entry["error"]=invalid_.value(action);}
  else if(restoreFailedKey_.contains(action)&&!actual.isEmpty()&&commandMatches){
   entry["state"]="change_failed";entry["bound"]=true;entry["previous"]=previous_.value(action,lastApplied_.value(action,requested));entry["settings"]=putgd::strings::platform::labwc_bridge_backend::budgie_control_center();
   if(conflicts_.contains(action))entry["conflict"]=conflicts_.value(action);
  }
  else if(commandEdited_.contains(action)||(!actual.isEmpty()&&!commandMatches)){entry["state"]="removed";entry["reason"]="command_changed";entry["previous"]=previous_.value(action,lastApplied_.value(action,requested));entry["settings"]=putgd::strings::platform::labwc_bridge_backend::budgie_control_center();entry["actual"]=QJsonArray{};}
  else if(conflicts_.contains(action)){entry["state"]="shortcut_conflict";entry["error"]=putgd::strings::platform::labwc_bridge_backend::budgie_already_uses_key();entry["conflict"]=conflicts_.value(action);}
  else if(pending_.contains(action)||(applying_&&!settled_.contains(action))){entry["state"]="pending";if(!patience_.isActive()&&!applying_)entry["error"]=putgd::strings::platform::labwc_bridge_backend::hotkey_pending();}
  else if(desktopChanged_.contains(action)){
   entry["previous"]=previous_.value(action,lastApplied_.value(action,requested));entry["settings"]=putgd::strings::platform::labwc_bridge_backend::budgie_control_center();
   if(!actual.isEmpty()){entry["state"]="changed";entry["bound"]=true;}else entry["state"]="removed";
  }
  else if(!actual.isEmpty()){entry["state"]="bound";entry["bound"]=true;}
  else{entry["state"]="pending";entry["error"]=rcError_.isEmpty()?putgd::strings::platform::labwc_bridge_backend::rc_xml_has_no_entry():rcError_;}
  out[action]=entry;
 }
 return out;
}
void LabwcBridgeBackend::setPaused(bool paused,std::function<void(Error)> reply){
 if(paused==paused_){if(reply)reply({});return;}
 // Reconcile rc.xml before pausing so user-edited commands are never cleared during recording (Sol B3).
 if(paused)reconcileRc();
 paused_=paused;
 if(!paused){apply();if(reply)reply({});return;}
 // labwc runs a bound key's command instead of sending it to the recorder, so
 // only keys that still invoke put.gd come out of rc.xml while recording and go back afterwards.
 auto remaining=std::make_shared<int>(0);auto failure=std::make_shared<Error>();
 // A key still being written gets there after this, so it has to be emptied too.
 QSet<QString> keys=pending_;
 for(const auto& keybind:std::as_const(keybinds_)){
  if(!keybind.bridge.startsWith(ownPrefix)||keybind.command!=trigger(keybind.bridge.mid(ownPrefix.size())))continue;
  const auto action=keybind.bridge.mid(ownPrefix.size());
  if(!commandEdited_.contains(action)&&!keybind.key.isEmpty()&&keybind.key!="undefined")keys.insert(action);
 }
 if(keys.isEmpty()){report();if(reply)reply({});return;}
 for(const auto& action:std::as_const(keys)){
  ++*remaining;
  if(desktopChanged_.contains(action)&&!desktopKey_.value(action).isEmpty()){pausedDesktopKeys_.insert(action,desktopKey_.value(action));resumedDesktopBatchOk_.remove(action);}
  // put.gd empties this key itself: until resuming has written it again, its absence is no removal in Budgie Control Center (#3389).
  else settled_.remove(action);
  run({"set",entrySchema+':'+pathFor(action),"binding","''"},[remaining,failure,reply](int code,QString){if(code!=0)*failure={"shortcut_recording_failed",putgd::strings::platform::labwc_bridge_backend::budgie_did_not_accept_pausing(),{}};if(--*remaining==0&&reply)reply(*failure);});
 }
 report();
}
void LabwcBridgeBackend::clear(){
 // A clean quit leaves nothing behind in Budgie's settings or rc.xml. This runs
 // as the resident stops, so each call is bounded and synchronous.
 const auto call=[this](const QStringList& arguments)->QString{QProcess process;process.setProcessEnvironment(environment_);process.start("gsettings",arguments);if(!process.waitForFinished(1500)){process.kill();process.waitForFinished(500);return {};}return QString::fromUtf8(process.readAllStandardOutput()).trimmed();};
 const auto current=parseStrv(call({"get",schema,"custom-keybindings"}));
 QStringList others,ours;for(const auto& path:current)(path.startsWith(basePath+ownPrefix)?ours:others).append(path);
 if(ours.isEmpty())return;
 for(const auto& path:ours){call({"set",entrySchema+':'+path,"binding","''"});call({"set",entrySchema+':'+path,"command","''"});}
 call({"set",schema,"custom-keybindings",strv(others)});
 for(const auto& path:ours)call({"reset-recursively",entrySchema+':'+path});
 written_.clear();pending_.clear();pausedDesktopKeys_.clear();resumedDesktopBatchOk_.clear();
}
}
