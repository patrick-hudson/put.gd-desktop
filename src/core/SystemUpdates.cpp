#include "SystemUpdates.h"
#include "HostEnvironment.h"
#include <QFile>
#include <QJsonArray>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>
namespace putgd::update {
namespace {
constexpr qint64 maximumRepositoryFile=64*1024;
const QStringList& debTargets() {static const QStringList value{"ubuntu24.04","ubuntu26.04","debian13"};return value;}
const QList<Updater>& updaters() {
 static const QList<Updater> value{
 {"mintupdate","Update Manager","mintupdate",{}},
 {"plasma-discover","Discover","plasma-discover",{"--mode","update"}},
 {"gnome-software","GNOME Software","gnome-software",{"--mode=updates"}},
 {"update-manager","Software Updater","update-manager",{}}};
 return value;
}
QString readSmall(const QString& path,bool& exists) {
 QFile file(path);exists=file.exists();
 if(!exists||!file.open(QIODevice::ReadOnly)||file.size()>maximumRepositoryFile)return {};
 return QString::fromUtf8(file.readAll());
}
// deb822: stanzas separated by blank lines; continuation lines start with a space.
QList<QHash<QString,QString>> stanzas(const QString& text) {
 QList<QHash<QString,QString>> result;QHash<QString,QString> current;QString key;
 for(const auto& line:text.split('\n')) {
  if(line.trimmed().isEmpty()){if(!current.isEmpty())result.append(current);current.clear();key.clear();continue;}
  if(line.startsWith('#'))continue;
  if(line.startsWith(' ')||line.startsWith('\t')){if(!key.isEmpty())current[key]+='\n'+line.trimmed();continue;}
  const auto colon=line.indexOf(':');if(colon<=0)continue;
  key=line.left(colon).trimmed().toLower();current[key]=line.mid(colon+1).trimmed();
 }
 if(!current.isEmpty())result.append(current);
 return result;
}
// The INI sections of a .repo file, keys lowercased.
QList<QHash<QString,QString>> sections(const QString& text) {
 QList<QHash<QString,QString>> result;
 for(const auto& raw:text.split('\n')) {
  const auto line=raw.trimmed();
  if(line.isEmpty()||line.startsWith('#')||line.startsWith(';'))continue;
  if(line.startsWith('[')&&line.endsWith(']')){result.append({{"[id]",line.mid(1,line.size()-2)}});continue;}
  const auto equals=line.indexOf('=');
  if(equals>0&&!result.isEmpty())result.last()[line.left(equals).trimmed().toLower()]=line.mid(equals+1).trimmed();
 }
 return result;
}
bool falseValue(const QString& value) {return QStringList{"no","false","0","off"}.contains(value.trimmed().toLower());}
}
QStringList moveCommands(const QString& manager,const QString& channel) {
 // The package installs both channels' files under /usr/share/putgd/repo,
 // byte for byte what each channel's package installs, so dpkg takes the next
 // package without a conffile prompt.
 if(manager=="pacman")return {"sudo install -m 644 /usr/share/putgd/repo/putgd-"+channel+".conf /etc/pacman.d/putgd.conf", "sudo pacman-key --add /usr/share/putgd/repo/putgd-"+channel+".asc", "sudo pacman-key --lsign-key "+QString(channel=="nightly"?"4032E28D893BAF66F4AC23D9A11D38D55536B371":"C0962EFA929F5A5477A4509C0CC9E5A0F0B6FC1C"), installFromRepositoryCommand(manager,channel)};
 if(manager=="apt")return {"sudo install -m 644 /usr/share/putgd/repo/putgd-"+channel+".sources /etc/apt/sources.list.d/putgd.sources","sudo apt update",installFromRepositoryCommand(manager,channel)};
 return {"sudo install -m 644 /usr/share/putgd/repo/putgd-"+channel+".repo /etc/yum.repos.d/putgd.repo",installFromRepositoryCommand(manager,channel)};
}
QString installFromRepositoryCommand(const QString& manager,const QString& channel) {
 if(manager=="pacman")return "sudo pacman -Syuu putgd";
 return manager=="apt"?"sudo apt install --allow-downgrades putgd/"+channel:QString("sudo dnf distro-sync --refresh putgd");
}
QString channelDocs() {return "https://github.com/putgd/put.gd-desktop/blob/main/docs/release/package-repositories.md#switching-channels";}
UpdaterChoice softwareUpdater(const QString& currentDesktop,const std::function<QString(const QString&)>& which) {
 const auto desktops=currentDesktop.toLower().split(':',Qt::SkipEmptyParts);
 const auto preferred=desktops.contains("x-cinnamon")||desktops.contains("cinnamon")?QString("mintupdate"):
  desktops.contains("kde")?QString("plasma-discover"):desktops.contains("gnome")?QString("gnome-software"):QString();
 QList<Updater> order;
 for(const auto& updater:updaters())if(updater.id==preferred)order.append(updater);
 for(const auto& updater:updaters())if(updater.id!=preferred)order.append(updater);
 for(auto updater:order) {
  const auto path=which(updater.program);
  if(!path.isEmpty()){updater.program=path;return {true,updater};}
 }
 return {};
}
QJsonObject systemAction(const QString& target,const QString& root,const QString& repository,const UpdaterChoice& choice) {
 const bool deb=debTargets().contains(target),rpm=target=="fedora44"||target=="fedora45",arch=target=="archlinux";
 if(!deb&&!rpm&&!arch)return {{"kind","download"},{"repository","none"}};
 const QString file=arch?"/etc/pacman.d/putgd.conf":deb?"/etc/apt/sources.list.d/putgd.sources":"/etc/yum.repos.d/putgd.repo";
 bool exists=false;const auto text=readSmall(root+file,exists);
 if(!exists)return {{"kind","download"},{"repository","absent"},{"file",file}};
 // Only this build's repository counts; anything else is the user's own setup.
 // An RPM's file names $releasever, or this build's release in files written before Fedora 45 had a build.
 const auto base=repository+(deb?"/apt/"+target:QString("/rpm/fedora/"));
 const QStringList rpmReleases{"$releasever",target.mid(6)};
 QString state="other",channel;
 if(deb) {
  static const QRegularExpression whitespace("\\s+");
  for(const auto& stanza:stanzas(text)) {
   if(!stanza.value("types").split(' ',Qt::SkipEmptyParts).contains("deb"))continue;
   if(!stanza.value("uris").split(whitespace,Qt::SkipEmptyParts).contains(base))continue;
   channel=stanza.value("suites").section(' ',0,0);
   state=stanza.contains("enabled")&&falseValue(stanza.value("enabled"))?"disabled":"managed";
   if(state=="managed")break;
  }
 } else if(arch) {
  for(const auto& section:sections(text)) {
   const auto id=section.value("[id]");
   if((id=="putgd-nightly"||id=="putgd-stable")&&section.value("server")==repository+"/pacman/x86_64/"+id.mid(6)){
    channel=id.mid(6);state="managed";break;
   }
  }
 } else {
  for(const auto& section:sections(text)) {
   const auto url=section.value("baseurl");
   const auto release=std::find_if(rpmReleases.cbegin(),rpmReleases.cend(),[&](const QString& r){return url.startsWith(base+r+"/x86_64/");});
   if(release==rpmReleases.cend())continue;
   channel=url.mid(base.size()+release->size()+8).section('/',0,0);
   state=section.contains("enabled")&&falseValue(section.value("enabled"))?"disabled":"managed";
   if(state=="managed")break;
  }
 }
 if(state!="managed")return {{"kind","download"},{"repository",state},{"file",file}};
 QJsonObject result{{"kind","software-updates"},{"manager",arch?"pacman":deb?"apt":"dnf"},{"repository","managed"},{"file",file},{"channel",channel},
  {"command",arch?"sudo pacman -Syu":deb?"sudo apt update && sudo apt upgrade":"sudo dnf upgrade --refresh"},{"updater",QJsonValue()},{"otherChannel",QJsonValue()},{"older",QJsonValue()}};
 if(channel=="nightly"||channel=="stable"){
  const auto other=channel=="nightly"?QString("stable"):QString("nightly");
  result["otherChannel"]=QJsonObject{{"channel",other},{"commands",QJsonArray::fromStringList(moveCommands(result["manager"].toString(),other))},{"docs",channelDocs()}};
 }
 if(choice.found)result["updater"]=QJsonObject{{"id",choice.updater.id},{"name",choice.updater.name},{"program",choice.updater.program},
  {"arguments",QJsonArray::fromStringList(choice.updater.arguments)}};
 return result;
}
QJsonObject systemAction(const QString& target) {
 const auto choice=softwareUpdater(qEnvironmentVariable("XDG_CURRENT_DESKTOP"),[](const QString& program){return QStandardPaths::findExecutable(program);});
#ifdef PUTGD_TESTING_HOOKS
 const auto root=qEnvironmentVariable("PUTGD_UPDATE_SYSTEM_ROOT");
#else
 const QString root;
#endif
 return systemAction(target,root,packageRepository(),choice);
}
bool openSoftwareUpdates(const QJsonObject& action) {
 const auto updater=action["updater"].toObject();
 if(action["kind"]!="software-updates"||updater.isEmpty())return false;
 // Only the updaters this file knows, at the path it found.
 const auto id=updater["id"].toString();
 const auto known=std::find_if(updaters().cbegin(),updaters().cend(),[&](const Updater& u){return u.id==id;});
 if(known==updaters().cend())return false;
 // The updater outlives the short-lived putgd-cli child that starts it, so it
 // must not inherit that child's pipes: Discover logs to stderr and died of
 // SIGPIPE once the resident closed them (k72). It gets the host's libraries
 // and Qt plugins, not the AppImage's (#326).
 return host::startDetached(updater["program"].toString(),known->arguments);
}
}
