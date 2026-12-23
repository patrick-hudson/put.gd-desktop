#include "platform/gnome/GnomeExtensionSetup.h"
#include "platform/gnome/GnomeProtocol.h"
#include "core/HostEnvironment.h"
#include "core/SaveFile.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusReply>
#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QUuid>
#include <QVariantMap>
#include <algorithm>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include "putgd/strings/platform.h"

namespace putgd::gnome {
namespace {
constexpr auto shellService="org.gnome.Shell";
constexpr auto shellPath="/org/gnome/Shell";
constexpr auto extensionsInterface="org.gnome.Shell.Extensions";
constexpr auto propertiesInterface="org.freedesktop.DBus.Properties";
constexpr char settingsSchema[]="org.gnome.shell";
// Shell's ExtensionState values (js/misc/extensionUtils.js, unchanged from GNOME 50 to 51).
constexpr int extensionActive=1,extensionError=3,extensionOutOfDate=4,extensionActivating=8;
const QString loginMessage=putgd::strings::platform::gnome_extension_setup::log_out_back_in_once();

SetupStatus status(const QString& state,const QString& code,const QString& message,QJsonObject details={}){
 return {state,code,message,std::move(details)};
}
SetupStatus ready(QJsonObject details={}){return {"ready",{},{},std::move(details)};}
SetupStatus loginRequired(QJsonObject details={}){return status("login_required","gnome_login_required",loginMessage,std::move(details));}

struct UserCopy {
 bool exists=false;
 bool managed=false;
 int version=0;
 QStringList files;
};
QString fileSha256(const QString& path){
 QFile file(path);if(!file.open(QIODevice::ReadOnly))return {};
 QCryptographicHash hash(QCryptographicHash::Sha256);if(!hash.addData(&file))return {};
 return QString::fromLatin1(hash.result().toHex());
}
// Whether the bundled extension differs from a managed user copy in any file, or in which files it has: a catalog
// change can touch the generated strings.js alone, and metadata.json can change without a new version.
bool bundleDiffers(const QString& bundledDir,const QString& userDir){
 const QDir bundled(bundledDir),user(userDir);
 auto names=bundled.entryList(QDir::Files,QDir::Name),held=user.entryList(QDir::Files,QDir::Name);
 if(names!=held)return true;
 return std::any_of(names.cbegin(),names.cend(),[&](const QString& name){return fileSha256(bundled.filePath(name))!=fileSha256(user.filePath(name));});
}
int metadataVersion(const QString& directory){
 QFile file(QDir(directory).filePath("metadata.json"));if(!file.open(QIODevice::ReadOnly))return 0;
 return QJsonDocument::fromJson(file.readAll()).object()["version"].toInt();
}
// An owned copy has our marker and every file listed there unchanged. A directory
// without one (or with an edited file) is treated as the user's.
UserCopy inspectUserCopy(const QString& path){
 UserCopy copy;
 const QFileInfo info(path);
 if(!info.exists()&&!info.isSymLink())return copy;
 copy.exists=true;
 if(info.isSymLink()||!info.isDir())return copy;
 const auto markerPath=QDir(path).filePath(copyMarkerName);
 const QFileInfo marker(markerPath);
 if(!marker.isFile()||marker.isSymLink())return copy;
 QFile file(markerPath);if(!file.open(QIODevice::ReadOnly))return copy;
 const auto document=QJsonDocument::fromJson(file.readAll()).object();
 if(document["managedBy"].toString()!="put.gd")return copy;
 const auto files=document["files"].toObject();if(files.isEmpty())return copy;
 // Only plain names: the marker decides which files later removal touches.
 for(const auto& name:files.keys())if(name.contains('/')||name=="."||name==".."||name==copyMarkerName)return copy;
 // A directory holding anything else has been added to since put.gd wrote it.
 QStringList expected=files.keys();expected.append(copyMarkerName);expected.sort();
 auto present=QDir(path).entryList(QDir::AllEntries|QDir::Hidden|QDir::NoDotAndDotDot);present.sort();
 if(present!=expected)return copy;
 for(auto it=files.begin();it!=files.end();++it){
  if(fileSha256(QDir(path).filePath(it.key()))!=it.value().toString())return copy;
  copy.files.append(it.key());
 }
 copy.managed=true;
 copy.version=document["extensionVersion"].toInt();
 return copy;
}
// Whether a copy's metadata.json lists this Shell major in "shell-version", as Shell checks at login.
bool declaresShell(const QString& directory,int major){
 QFile file(QDir(directory).filePath("metadata.json"));if(!file.open(QIODevice::ReadOnly))return false;
 const auto versions=QJsonDocument::fromJson(file.readAll()).object()["shell-version"].toArray();
 return std::any_of(versions.begin(),versions.end(),[&](const QJsonValue& value){return value.toString().split('.').value(0).toInt()==major;});
}
bool hasSystemCopy(const QStringList& dataDirs,int* version,QString* where=nullptr){
 for(const auto& dir:dataDirs){
  const QString path=QDir(dir).filePath(QStringLiteral("gnome-shell/extensions/")+extensionUuid);
  if(QFileInfo::exists(QDir(path).filePath("metadata.json"))){*version=metadataVersion(path);if(where)*where=path;return true;}
 }
 return false;
}
bool writeFile(const QString& path,const QByteArray& bytes){
 QSaveFile file(path);if(!file.open(QIODevice::WriteOnly))return false;
 if(file.write(bytes)!=bytes.size())return false;
 return putgd::commitSaved(file);
}
bool removeCopyFiles(const QString& userDir,const QStringList& files){
 const QDir dir(userDir);
 for(const auto& name:files)QFile::remove(dir.filePath(name));
 QFile::remove(dir.filePath(copyMarkerName));
 return QDir().rmdir(userDir);
}
// The files a stale directory's own marker lists and still match: a retired copy
// can be an older version with files this AppImage doesn't carry.
QStringList verifiedMarkerFiles(const QFileInfoList& contents){
 const auto plain=[](const QFileInfo& entry){return entry.isFile()&&!entry.isSymLink();};
 const auto markerEntry=std::find_if(contents.begin(),contents.end(),[](const QFileInfo& entry){return entry.fileName()==QLatin1String(copyMarkerName);});
 if(markerEntry==contents.end()||!plain(*markerEntry))return {};
 QFile file(markerEntry->filePath());if(!file.open(QIODevice::ReadOnly))return {};
 const auto marker=QJsonDocument::fromJson(file.read(1024*1024)).object();
 if(marker["managedBy"].toString()!="put.gd")return {};
 const auto listed=marker["files"].toObject();
 QStringList verified;
 // Only what is really in this directory is hashed, whatever the marker names.
 for(const auto& entry:contents)if(plain(entry)&&listed.contains(entry.fileName())&&fileSha256(entry.filePath())==listed[entry.fileName()].toString())verified.append(entry.fileName());
 return verified;
}
// A crash can leave a staging directory behind. Only what installCopy itself would
// have left goes: a real directory with its exact name, holding nothing but plain
// files named like the extension's or in its own marker. Anything else stays.
void removeStaleStaging(const QString& parent,QStringList bundled){
 bundled.append(copyMarkerName);
 static const QRegularExpression ownName(QRegularExpression::anchoredPattern(QStringLiteral("\\.putgd-extension-(new|old)-[0-9a-f]{32}")));
 for(const auto& directory:QDir(parent).entryInfoList(QDir::Dirs|QDir::NoSymLinks|QDir::Hidden|QDir::NoDotAndDotDot)){
  if(!ownName.match(directory.fileName()).hasMatch())continue;
  const QDir stale(directory.filePath());
  const auto contents=stale.entryInfoList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot);
  const auto expected=bundled+verifiedMarkerFiles(contents);
  const bool ours=std::all_of(contents.begin(),contents.end(),[&](const QFileInfo& entry){
   return entry.isFile()&&!entry.isSymLink()&&expected.contains(entry.fileName());
  });
  if(!ours)continue;
  for(const auto& entry:contents)QFile::remove(entry.filePath());
  QDir().rmdir(stale.path());
 }
}
// A copy fails partway only in the staging directory; the live copy is replaced
// by rename. `replaced` is the owned copy being updated, if there is one.
std::optional<QString> installCopy(const QString& bundledDir,const QString& userDir,int version,const UserCopy& replaced){
 const QDir source(bundledDir);
 const auto names=source.entryList(QDir::Files);
 if(names.isEmpty())return putgd::strings::platform::gnome_extension_setup::the_appimages_extension_files_are();
 const QFileInfo target(userDir);
 const auto base=target.path();
 if(!QDir().mkpath(base))return putgd::strings::platform::gnome_extension_setup::cannot_create_base(base);
 const auto id=QUuid::createUuid().toString(QUuid::Id128);
 const auto parentOfExtensions=QFileInfo(base).path();
 removeStaleStaging(parentOfExtensions,names);
 const bool replacing=replaced.managed;
 const auto staging=QDir(parentOfExtensions).filePath(".putgd-extension-new-"+id);
 const auto retired=QDir(parentOfExtensions).filePath(".putgd-extension-old-"+id);
 if(!QDir().mkpath(staging))return putgd::strings::platform::gnome_extension_setup::cannot_create_staging(staging);
 QJsonObject files;
 const auto abandon=[&](const QString& reason){
  for(const auto& name:names)QFile::remove(QDir(staging).filePath(name));
  QFile::remove(QDir(staging).filePath(copyMarkerName));
  QDir().rmdir(staging);
  return std::optional<QString>(reason);
 };
 for(const auto& name:names){
  const auto copied=QDir(staging).filePath(name);
  if(!QFile::copy(source.filePath(name),copied))return abandon(putgd::strings::platform::gnome_extension_setup::cannot_copy_name(name));
  QFile::setPermissions(copied,QFile::ReadOwner|QFile::WriteOwner|QFile::ReadGroup|QFile::ReadOther);
  files[name]=fileSha256(copied);
 }
 const QJsonObject marker{{"managedBy","put.gd"},{"schemaVersion",1},{"extensionVersion",version},{"files",files}};
 if(!writeFile(QDir(staging).filePath(copyMarkerName),QJsonDocument(marker).toJson()))return abandon(putgd::strings::platform::gnome_extension_setup::cannot_write_copy_marker_name(copyMarkerName));
 if(replacing&&!QDir().rename(userDir,retired))return abandon(putgd::strings::platform::gnome_extension_setup::cannot_replace_user_dir(userDir));
 if(!QDir().rename(staging,userDir)){
  if(replacing)QDir().rename(retired,userDir);
  return abandon(putgd::strings::platform::gnome_extension_setup::cannot_write_user_dir(userDir));
 }
 // The files inspectUserCopy verified, and nothing else that may have appeared since.
 if(replacing)removeCopyFiles(retired,replaced.files);
 return std::nullopt;
}
QString settingsReason(const ProcessResult& result){
 if(!result.started)return putgd::strings::platform::failure::gsettings_missing();
 const auto error=result.standardError.trimmed();
 return error.isEmpty()?putgd::strings::platform::gnome_extension_setup::gsettings_exited_with_exit_code(result.exitCode):error;
}
SetupStatus settingsUnavailable(const ProcessResult& result){
 return status("settings_unavailable","gnome_settings_unavailable",
  putgd::strings::platform::gnome_extension_setup::extension_list_unchanged(settingsReason(result)));
}
SetupStatus installFailed(const QString& reason){
 return status("install_failed","gnome_extension_install_failed",putgd::strings::platform::gnome_extension_setup::install_failed(reason));
}
ProcessResult runGet(const SetupInputs& in,const QString& key){return in.gsettings(in.settingsEnvironment,{"get",settingsSchema,key});}
// dconf reads its user database itself (from HOME or XDG_CONFIG_HOME, or through
// XDG_RUNTIME_DIR for a service-backed one, with the profile from DCONF_PROFILE or
// the XDG dirs) but writes through dconf-service. A gsettings child whose values
// differ reads one database and writes the session's, and a list built from that
// read turns off the user's other extensions (#2307). So the list is written only
// from a read made with dconf-service's own values.
std::optional<SetupStatus> unconfirmedSettings(const SetupInputs& in){
 if(in.settingsConfirmed)return std::nullopt;
 return status("settings_unavailable","gnome_settings_unavailable",
  putgd::strings::platform::gnome_extension_setup::put_gd_didnt_change_gnomes());
}
int shellMajor(const QString& version){return version.split('.').value(0).toInt();}
constexpr const char* settingsVariables[]={"HOME","XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_RUNTIME_DIR","XDG_DATA_DIRS","XDG_CONFIG_DIRS","DCONF_PROFILE"};
constexpr auto dconfService="ca.desrt.dconf";
QProcessEnvironment parseEnviron(const QByteArray& bytes){
 QProcessEnvironment environment;
 for(const auto& entry:bytes.split('\0')){
  const auto separator=entry.indexOf('=');
  if(separator>0)environment.insert(QString::fromLocal8Bit(entry.left(separator)),QString::fromLocal8Bit(entry.mid(separator+1)));
 }
 return environment;
}
// The session bus and /proc behind dconfServiceEnvironment.
DconfServiceLookup sessionBusLookup(){
 DconfServiceLookup lookup;
 lookup.owner=[]{
  auto bus=QDBusConnection::sessionBus();
  auto* daemon=bus.interface();
  if(!bus.isConnected()||!daemon)return QString();
  // Any call starts it: the bus activates ca.desrt.dconf on demand.
  const auto ping=bus.call(QDBusMessage::createMethodCall(dconfService,"/ca/desrt/dconf","org.freedesktop.DBus.Peer","Ping"),QDBus::Block,5000);
  if(ping.type()!=QDBusMessage::ReplyMessage)return QString();
  const QDBusReply<QString> owner=daemon->serviceOwner(dconfService);
  return owner.isValid()?owner.value():QString();
 };
 const auto number=[](QDBusReply<uint> (QDBusConnectionInterface::*query)(const QString&)const){
  return [query](const QString& name)->std::optional<uint>{
   auto* daemon=QDBusConnection::sessionBus().interface();
   if(!daemon)return std::nullopt;
   const auto reply=(daemon->*query)(name);
   return reply.isValid()?std::optional<uint>(reply.value()):std::nullopt;
  };
 };
 lookup.pid=number(&QDBusConnectionInterface::servicePid);
 lookup.uid=number(&QDBusConnectionInterface::serviceUid);
 lookup.environ=[](uint pid)->std::optional<QByteArray>{
  const auto proc=QStringLiteral("/proc/%1").arg(pid);
  struct stat info{};
  if(::stat(QFile::encodeName(proc).constData(),&info)!=0||info.st_uid!=::getuid())return std::nullopt;
  QFile file(proc+QStringLiteral("/environ"));
  if(!file.open(QIODevice::ReadOnly))return std::nullopt;
  return file.readAll();
 };
 return lookup;
}
// HOME, XDG_DATA_HOME and XDG_DATA_DIRS from the systemd user manager, which starts
// the Shell: where it looks for extension files. Asked over the session bus, because
// `systemctl --user` finds the manager through XDG_RUNTIME_DIR. Empty when it didn't answer.
std::optional<QProcessEnvironment> systemdManagerEnvironment(){
 auto call=QDBusMessage::createMethodCall("org.freedesktop.systemd1","/org/freedesktop/systemd1",propertiesInterface,"Get");
 call.setArguments({QStringLiteral("org.freedesktop.systemd1.Manager"),QStringLiteral("Environment")});
 const auto reply=QDBusConnection::sessionBus().call(call,QDBus::Block,3000);
 if(reply.type()!=QDBusMessage::ReplyMessage||reply.arguments().isEmpty())return std::nullopt;
 return parseEnviron(reply.arguments().first().value<QDBusVariant>().variant().toStringList().join(QChar(0)).toLocal8Bit());
}
// The named variables as `from` has them, unset where it has none; `base` unchanged without `from`.
template<std::size_t N>
QProcessEnvironment withValues(QProcessEnvironment base,const std::optional<QProcessEnvironment>& from,const char* const (&names)[N]){
 if(from)for(const auto* name:names){
  const auto key=QString::fromLatin1(name);
  if(from->contains(key))base.insert(key,from->value(key));
  else base.remove(key);
 }
 return base;
}
constexpr const char* fileVariables[]={"HOME","XDG_DATA_HOME","XDG_DATA_DIRS"};
ProcessResult runGsettings(const QProcessEnvironment& environment,const QStringList& arguments){
 ProcessResult result;
 const auto program=host::findProgram("gsettings",environment);
 if(program.isEmpty())return result;
 QProcess process;process.setProcessEnvironment(environment);process.setProgram(program);process.setArguments(arguments);
 process.setStandardInputFile(QProcess::nullDevice());
 process.start();
 if(!process.waitForStarted(5000))return result;
 result.started=true;
 if(!process.waitForFinished(10000)){process.kill();process.waitForFinished(1000);result.exitCode=-1;result.standardError=putgd::strings::platform::gnome_extension_setup::gsettings_timed_out();return result;}
 result.exitCode=process.exitStatus()==QProcess::NormalExit?process.exitCode():-1;
 result.standardOutput=QString::fromUtf8(process.readAllStandardOutput());
 result.standardError=QString::fromUtf8(process.readAllStandardError());
 return result;
}
}

std::optional<QProcessEnvironment> dconfServiceEnvironment(const DconfServiceLookup& lookup){
 const auto owner=lookup.owner();
 if(owner.isEmpty())return std::nullopt;
 const auto pid=lookup.pid(owner);
 const auto uid=lookup.uid(owner);
 if(!pid||!uid||*pid==0||*uid!=::getuid())return std::nullopt;
 const auto bytes=lookup.environ(*pid);
 if(!bytes||bytes->isEmpty())return std::nullopt;
 // A restart between the lookups would pair one service's name with another's process.
 if(lookup.owner()!=owner)return std::nullopt;
 return parseEnviron(*bytes);
}

std::optional<QStringList> parseStringList(const QString& raw){
 auto text=raw.trimmed();
 if(text.startsWith("@as "))text=text.mid(4).trimmed();
 if(text.size()<2||text.front()!='['||text.back()!=']')return std::nullopt;
 QStringList values;
 qsizetype position=1;
 const auto end=text.size()-1;
 const auto skipBlank=[&]{while(position<end&&text[position].isSpace())++position;};
 skipBlank();
 if(position==end)return values;
 while(position<end){
  const auto quote=text[position];
  if(quote!='\''&&quote!='"')return std::nullopt;
  ++position;
  QString value;
  bool closed=false;
  for(;position<end;++position){
   const auto c=text[position];
   if(c=='\\'){if(++position==end)return std::nullopt;value+=text[position];continue;}
   if(c==quote){closed=true;++position;break;}
   value+=c;
  }
  if(!closed)return std::nullopt;
  values.append(value);
  skipBlank();
  if(position==end)break;
  if(text[position]!=',')return std::nullopt;
  ++position;
  skipBlank();
  if(position==end)return std::nullopt;
 }
 return values;
}
// Inserts before the closing bracket, so every existing entry keeps its exact text.
std::optional<QString> appendToStringList(const QString& raw,const QString& value){
 const auto parsed=parseStringList(raw);
 if(!parsed)return std::nullopt;
 const auto trimmed=raw.trimmed();
 if(parsed->isEmpty())return QStringLiteral("['%1']").arg(value);
 auto text=trimmed;
 if(text.startsWith("@as "))text=text.mid(4).trimmed();
 text.chop(1);
 return QStringLiteral("%1, '%2']").arg(text,value);
}

SetupStatus runExtensionSetup(const SetupInputs& in){
 auto shell=in.shell();
 if(shell.version.isEmpty())return status("checking",{},putgd::strings::platform::gnome_extension_setup::waiting_gnome_shell());
 const auto major=shellMajor(shell.version);
 QJsonObject details{{"shellVersion",shell.version}};
 if(!supportedShellMajor(major))return status("unsupported_shell","gnome_shell_unsupported",
  putgd::strings::platform::gnome_extension_setup::put_gds_gnome_extension_gnome(shell.version),details);

 const auto userDir=QDir(in.dataHome).filePath(QStringLiteral("gnome-shell/extensions/")+extensionUuid);
 auto userCopy=inspectUserCopy(userDir);
 int systemVersion=0;
 QString systemDir;
 const bool systemCopy=hasSystemCopy(in.dataDirs,&systemVersion,&systemDir);
 const auto loadedPath=shell.extension["path"].toString();
 bool loginNeededForFiles=false;

 // A copy we installed earlier would shadow a system package, including a newer one.
 if(userCopy.managed&&systemCopy){
  if(!removeCopyFiles(userDir,userCopy.files))return installFailed(putgd::strings::platform::gnome_extension_setup::cannot_remove_the_old_copy(userDir));
  loginNeededForFiles=loadedPath==userDir;
  userCopy={};
 }
 if(userCopy.exists&&!userCopy.managed){
  details["path"]=userDir;
  return status("foreign_user_copy","gnome_foreign_extension",
   putgd::strings::platform::gnome_extension_setup::a_copy_of_the_put(userDir),details);
 }
 if(systemCopy)details["installedVersion"]=systemVersion;

 if(!systemCopy){
  if(in.bundledDir.isEmpty())return status("not_installed","gnome_extension_missing",putgd::strings::platform::gnome_extension_setup::put_gds_gnome_extension_is_not(),details);
  // Before anything is written: a blocked system must not gain a copy or a setting.
  const auto allowReply=runGet(in,"allow-extension-installation");
  if(allowReply.started&&allowReply.exitCode==0&&allowReply.standardOutput.trimmed()=="false")
   return status("extension_blocked","gnome_extension_blocked",putgd::strings::platform::gnome_extension_setup::system_does_not_allow_per(),details);
  const auto bundledVersion=metadataVersion(in.bundledDir);
  const bool replacing=userCopy.managed;
  // Keep a copy in step with this AppImage; an older image never downgrades a newer copy.
  const bool newer=!replacing||bundledVersion>userCopy.version;
  const bool changed=!newer&&bundledVersion==userCopy.version&&bundleDiffers(in.bundledDir,userDir);
  if(newer||changed){
   if(auto error=installCopy(in.bundledDir,userDir,bundledVersion,userCopy))return installFailed(*error);
   // A replaced copy still loaded from memory; the next login picks up the new one.
   if(replacing&&(newer||changed))loginNeededForFiles=loginNeededForFiles||loadedPath==userDir;
  }
  details["installedVersion"]=bundledVersion;
 }else if(systemVersion<in.packagedVersion){
  // Never a user copy beside a system one, so an AppImage can't fix this itself.
  details["path"]=userDir;
  details["packagedVersion"]=in.packagedVersion;
  return status("system_copy_outdated","gnome_system_extension_outdated",
   putgd::strings::platform::gnome_extension_setup::the_put_gd_extension_installed(systemVersion, in.packagedVersion),details);
 }

 // The settings: a user copy needs the Shell to allow per-user extensions; a
 // deliberate disable (the Extensions app, gnome-extensions disable) is respected.
 const auto disabledReply=runGet(in,"disabled-extensions");
 if(!disabledReply.started||disabledReply.exitCode!=0)return settingsUnavailable(disabledReply);
 const auto disabled=parseStringList(disabledReply.standardOutput);
 if(disabled&&disabled->contains(extensionUuid))
  return status("disabled_by_user","gnome_extension_disabled",putgd::strings::platform::gnome_extension_setup::the_put_gd_extension_is(),details);

 const auto disableUserReply=runGet(in,"disable-user-extensions");
 const bool userExtensionsOff=disableUserReply.started&&disableUserReply.exitCode==0&&disableUserReply.standardOutput.trimmed()=="true";

 const auto enabledReply=runGet(in,"enabled-extensions");
 if(!enabledReply.started||enabledReply.exitCode!=0)return settingsUnavailable(enabledReply);
 const auto enabled=parseStringList(enabledReply.standardOutput);
 if(!enabled)return settingsUnavailable({true,enabledReply.exitCode,{},putgd::strings::platform::gnome_extension_setup::unexpected_reply_with(enabledReply.standardOutput.trimmed())});
 bool enabledChanged=false;
 if(!enabled->contains(extensionUuid)){
  const auto appended=appendToStringList(enabledReply.standardOutput,extensionUuid);
  if(!appended)return settingsUnavailable({true,0,{},putgd::strings::platform::gnome_extension_setup::unexpected_reply()});
  const auto writable=in.gsettings(in.settingsEnvironment,{"writable",settingsSchema,"enabled-extensions"});
  if(writable.started&&writable.exitCode==0&&writable.standardOutput.trimmed()=="false")
   return status("settings_locked","gnome_settings_locked",putgd::strings::platform::gnome_extension_setup::gnomes_extension_list_is_locked(),details);
  if(auto refused=unconfirmedSettings(in)){refused->details=details;return *refused;}
  const auto write=in.gsettings(in.settingsEnvironment,{"set",settingsSchema,"enabled-extensions",*appended});
  if(!write.started||write.exitCode!=0)return settingsUnavailable(write);
  enabledChanged=true;
 }

 if(userExtensionsOff)
  return status("user_extensions_disabled","gnome_user_extensions_off",putgd::strings::platform::gnome_extension_setup::gnome_extensions_are_turned_off(),details);
 shell=in.shell();
 for(int waited=0;waited<100&&!QThread::currentThread()->isInterruptionRequested();++waited){
  const auto current=shell.extension.value("state").toInt();
  // The Shell calls an extension an error while it still loads it, for seconds at a login (#2879).
  // A real failure comes with a text.
  const bool loading=current==extensionError&&shell.extension.value("error").toString().isEmpty();
  if(!loading&&(!enabledChanged||waited>=30||shell.extension.isEmpty()||current==extensionActive||current==extensionError||current==extensionOutOfDate))break;
  QThread::msleep(100);
  shell=in.shell();
 }
 const auto extension=shell.extension;
 details["loaded"]=extension["version"].toInt();
 details["installedVersion"]=systemCopy?systemVersion:details.value("installedVersion");
 const auto current=extension["state"].toInt();
 const auto error=extension["error"].toString();
 // Shell decides OUT_OF_DATE once, at login, from the metadata.json it read then. When the copy
 // on disk now lists this Shell (a package update that added this GNOME version), a new login
 // loads it; a copy that still doesn't is a failure a login won't fix, so neither an unloaded
 // extension nor an OUT_OF_DATE one asks for a login then.
 const bool declared=declaresShell(systemCopy?systemDir:userDir,major);
 if((extension.isEmpty()||current==extensionOutOfDate)&&declared)return loginRequired(details);
 if(extension.isEmpty()||current==extensionError||current==extensionOutOfDate)
  return status("extension_error","gnome_extension_error",
   error.isEmpty()?putgd::strings::platform::gnome_extension_setup::extension_failed():putgd::strings::platform::gnome_extension_setup::extension_failed_with(error),details);
 if(loginNeededForFiles)return loginRequired(details);
 if(current==extensionActive||current==extensionActivating)return extension["version"].toInt()<in.packagedVersion?loginRequired(details):ready(details);
 // The Shell knows the extension but hasn't activated it (screen locked, or still starting).
 return status("checking",{},putgd::strings::platform::gnome_extension_setup::waiting_gnome_shell_to_start(),details);
}

SetupStatus removeOwnedUserCopy(const SetupInputs& in){
 const auto userDir=QDir(in.dataHome).filePath(QStringLiteral("gnome-shell/extensions/")+extensionUuid);
 const auto copy=inspectUserCopy(userDir);
 if(copy.exists&&!copy.managed)return status("foreign_user_copy","gnome_foreign_extension",
  putgd::strings::platform::gnome_extension_setup::the_copy_in_user_dir(userDir));
 // With a system package installed the entry is the package's now; keep it.
 // Without one, a stale entry is cleared even if the copy is already gone.
 int systemVersion=0;
 if(!hasSystemCopy(in.dataDirs,&systemVersion)){
  // The setting goes first, so a failure here leaves a working install, not a stale entry.
  // An unconfirmed read can't say put.gd's entry is absent either, so nothing is removed.
  if(auto refused=unconfirmedSettings(in))return *refused;
  const auto enabledReply=runGet(in,"enabled-extensions");
  if(!enabledReply.started||enabledReply.exitCode!=0)return settingsUnavailable(enabledReply);
  const auto enabled=parseStringList(enabledReply.standardOutput);
  if(!enabled)return settingsUnavailable({true,enabledReply.exitCode,{},putgd::strings::platform::gnome_extension_setup::unexpected_reply_with(enabledReply.standardOutput.trimmed())});
  if(enabled->contains(extensionUuid)){
   QStringList quoted;
   for(const auto& entry:*enabled)if(entry!=extensionUuid)quoted.append(QStringLiteral("'%1'").arg(QString(entry).replace('\\',QStringLiteral("\\\\")).replace('\'',QStringLiteral("\\'"))));
   const auto write=in.gsettings(in.settingsEnvironment,{"set",settingsSchema,"enabled-extensions","["+quoted.join(", ")+"]"});
   if(!write.started||write.exitCode!=0)return settingsUnavailable(write);
  }
 }
 if(copy.managed&&!removeCopyFiles(userDir,copy.files))return status("install_failed","gnome_extension_install_failed",putgd::strings::platform::gnome_extension_setup::put_gd_couldnt_remove_its(userDir));
 return ready({{"removed",copy.managed}});
}

SetupStatus reportedSetup(const SetupStatus& last,bool helperReady,int loadedVersion,int packagedVersion){
 if(!helperReady)return last;
 // The write failed, so the disk doesn't hold what a connected helper implies.
 if(last.state=="install_failed")return last;
 if(loadedVersion>=packagedVersion)return {"ready",{},{},last.details};
 // Only suggest a new login after setup has verified the staged files and settings.
 // A failed settings read after staging is harmless here: the bridge is already active.
 if(last.state!="ready"&&last.state!="login_required"&&last.state!="settings_unavailable")return last;
 return {"login_required","gnome_extension_updated",putgd::strings::platform::gnome_extension_setup::the_put_gd_gnome_shell(),
  {{"loaded",loadedVersion},{"packaged",packagedVersion}}};
}

QJsonObject SetupStatus::toJson()const{
 QJsonObject result{{"state",state}};
 if(!code.isEmpty())result["code"]=code;
 if(!message.isEmpty())result["message"]=message;
 if(!details.isEmpty())result["details"]=details;
 return result;
}

bool ownedCopyMarkerExists(const SetupInputs& in){
 return QFileInfo::exists(QDir(in.dataHome).filePath(QStringLiteral("gnome-shell/extensions/%1/%2").arg(extensionUuid,copyMarkerName)));
}

SetupInputs setupInputs(const QProcessEnvironment& resident,const std::optional<QProcessEnvironment>& session,const std::optional<QProcessEnvironment>& writer){
 SetupInputs inputs;
 inputs.settingsConfirmed=writer.has_value();
 inputs.settingsEnvironment=withValues(resident,writer,settingsVariables);
 // Where the Shell finds extension files: the session's values, or the resident's own.
 const auto files=withValues(resident,session,fileVariables);
 // Without HOME, GLib uses the password database's home.
 QString home=files.value("HOME");
 if(home.isEmpty())if(const auto* entry=::getpwuid(::getuid()))home=QString::fromLocal8Bit(entry->pw_dir);
 inputs.dataHome=files.contains("XDG_DATA_HOME")?files.value("XDG_DATA_HOME"):QDir(home).filePath(".local/share");
 inputs.dataDirs=files.value("XDG_DATA_DIRS","/usr/local/share:/usr/share").split(':',Qt::SkipEmptyParts);
 inputs.packagedVersion=gnome::extensionVersion;
 inputs.gsettings=runGsettings;
 return inputs;
}

SetupInputs defaultSetupInputs(){
 // A resident started with private XDG directories or HOME (the lab harness) must
 // still read the database dconf-service writes, or `gsettings get` would read a
 // different one than the `gsettings set` it follows and could drop real entries.
 auto inputs=setupInputs(host::environment(),systemdManagerEnvironment(),dconfServiceEnvironment(sessionBusLookup()));
 // Only inside an AppImage is the extension next to this binary.
 const auto current=QProcessEnvironment::systemEnvironment();
 if(host::insideAppDir(current,QCoreApplication::applicationFilePath()))
  inputs.bundledDir=QDir(current.value("APPDIR")).filePath(QStringLiteral("usr/share/gnome-shell/extensions/")+extensionUuid);
 inputs.shell=[]{
  ShellFacts facts;
  auto bus=QDBusConnection::sessionBus();
  auto property=QDBusMessage::createMethodCall(shellService,shellPath,propertiesInterface,"Get");
  property.setArguments({QString::fromLatin1(extensionsInterface),QStringLiteral("ShellVersion")});
  const auto versionReply=bus.call(property,QDBus::Block,2000);
  if(versionReply.type()!=QDBusMessage::ReplyMessage||versionReply.arguments().isEmpty())return facts;
  facts.version=versionReply.arguments().first().value<QDBusVariant>().variant().toString();
  auto info=QDBusMessage::createMethodCall(shellService,shellPath,extensionsInterface,"GetExtensionInfo");
  info.setArguments({QString::fromLatin1(extensionUuid)});
  const auto infoReply=bus.call(info,QDBus::Block,2000);
  if(infoReply.type()==QDBusMessage::ReplyMessage&&!infoReply.arguments().isEmpty())
   facts.extension=QJsonObject::fromVariantMap(qdbus_cast<QVariantMap>(infoReply.arguments().first()));
  return facts;
 };
 return inputs;
}
}
