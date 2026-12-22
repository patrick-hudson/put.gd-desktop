#include "PanelTone.h"
#include "ChildProcess.h"
#include "Theme.h"
#include "core/HostEnvironment.h"
#include <QColor>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <optional>
#ifdef Q_OS_LINUX
#include <QDBusConnection>
#endif

namespace putgd {
namespace {
// One key of one [group] in a KDE configuration file.
QString iniValue(const QString& text,const QString& group,const QString& key){
 bool inside=false;
 for(const auto& raw:text.split('\n')){
  const auto line=raw.trimmed();
  if(line.startsWith('[')){inside=line=="["+group+"]";continue;}
  if(inside&&line.startsWith(key+"="))return line.mid(key.size()+1).trimmed();
 }
 return {};
}
// Light when white text would be the weaker choice on it.
bool lightColour(const QColor& colour){return Theme::contrast(colour,Qt::black)>Theme::contrast(colour,Qt::white);}
// The "#rrggbb" of one key in one [section] of a TOML file ("" before the first). Omarchy's files hold one per line.
std::optional<bool> lightTomlColour(const QString& text,const QString& section,const QString& key){
 QString inside;
 for(const auto& raw:text.split('\n')){
  const auto line=raw.trimmed();
  if(line.startsWith('[')){inside=line.mid(1,line.indexOf(']')-1).trimmed();continue;}
  const auto equals=line.indexOf('=');if(inside!=section||equals<0||line.left(equals).trimmed()!=key)continue;
  const auto value=line.mid(equals+1).trimmed();const QColor colour(value.mid(1,7));
  if(value.size()>=9&&(value[0]=='"'||value[0]=='\'')&&value[1]=='#'&&colour.isValid())return lightColour(colour);
  return {};
 }
 return {};
}
// "r,g,b" as KDE colour schemes write it.
std::optional<bool> lightColour(const QString& value){
 const auto parts=value.split(',');if(parts.size()<3)return {};
 int rgb[3];for(int i=0;i<3;++i){bool ok=false;rgb[i]=parts[i].trimmed().toInt(&ok);if(!ok||rgb[i]<0||rgb[i]>255)return {};}
 return lightColour(QColor(rgb[0],rgb[1],rgb[2]));
}
QString readSmall(const QString& path){QFile file(path);return file.open(QIODevice::ReadOnly)&&file.size()<(1<<20)?QString::fromUtf8(file.readAll()):QString();}
// KDE reads ~/.config, then ~/.config/kdedefaults (written by the global theme),
// then XDG_CONFIG_DIRS, and the first file that sets a key wins.
QStringList cascade(const QString& name){
 const auto user=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
 QStringList files{user+"/"+name,user+"/kdedefaults/"+name};
 for(const auto& path:QStandardPaths::locateAll(QStandardPaths::GenericConfigLocation,name))if(!files.contains(path))files.append(path);
 return files;
}
// The first file in the cascade whose [group] sets key, whole, so decide() reads it.
QString firstSetting(const QString& name,const QString& group,const QString& key){
 for(const auto& path:cascade(name)){const auto text=readSmall(path);if(!iniValue(text,group,key).isEmpty())return text;}
 return {};
}
// Omarchy puts the theme in use here, and replaces the "theme" folder in it when another is chosen.
QString omarchyCurrent(){return QDir::homePath()+"/.local/state/omarchy/current";}
QStringList desktops(){return qEnvironmentVariable("XDG_CURRENT_DESKTOP").toLower().split(':',Qt::SkipEmptyParts);}
}
QString PanelTone::kdeSetting(const QString& file,const QString& group,const QString& key){return iniValue(firstSetting(file,group,key),group,key);}
std::pair<bool,QString> PanelTone::decide(const Inputs& in){
 const auto names=in.desktop.toLower().split(':',Qt::SkipEmptyParts);
 if(names.contains("kde")){
  const auto style=iniValue(in.plasmarc,"Theme","name").toLower();
  // A style with its own colours draws panels in its window colour.
  if(const auto tone=lightColour(iniValue(in.styleColors,"Colors:Window","BackgroundNormal")))return {*tone,"plasma-style"};
  if(style.contains("dark"))return {false,"plasmarc"};
  if(style.contains("light"))return {true,"plasmarc"};
  // The default Plasma style draws panels in the colour scheme's header
  // colours (window colours in schemes without a header group).
  for(const auto* group:{"Colors:Header","Colors:Window"})
   if(const auto tone=lightColour(iniValue(in.kdeglobals,QString::fromLatin1(group),"BackgroundNormal")))return {*tone,"kdeglobals"};
  // Plasma 6's own default, Breeze, has a light panel.
  return {true,"kde-default"};
 }
 if(names.contains("x-cinnamon")||names.contains("cinnamon")){
  const auto theme=in.cinnamonTheme.toLower();
  return theme.isEmpty()?std::pair<bool,QString>{false,"default"}:std::pair<bool,QString>{!theme.contains("dark"),"cinnamon-theme"};
 }
 if(names.contains("hyprland")){
  // As Omarchy's bar reads it: its own colour, or else the theme's background.
  for(const auto& shell:in.omarchyShell)if(const auto tone=lightTomlColour(shell,"bar","background"))return {*tone,"omarchy-theme"};
  if(const auto tone=lightTomlColour(in.omarchyColors,{},"background"))return {*tone,"omarchy-theme"};
 }
 if(names.contains("gnome")||names.contains("ubuntu")||names.contains("unity")||names.contains("pantheon"))return {false,"gnome-shell"};
 return {false,"default"};
}
PanelTone::PanelTone(QObject* parent):QObject(parent){
 debounce_.setSingleShot(true);debounce_.setInterval(300);
 connect(&debounce_,&QTimer::timeout,this,&PanelTone::refresh);
 if(desktops().contains("kde")){
  // Plasma rewrites both files atomically; watching the folder sees the swap.
  const auto config=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
  watcher_.addPath(config);
  connect(&watcher_,&QFileSystemWatcher::directoryChanged,&debounce_,qOverload<>(&QTimer::start));
 }
 if(desktops().contains("hyprland")&&QDir(omarchyCurrent()).exists()){
  watcher_.addPath(omarchyCurrent());
  connect(&watcher_,&QFileSystemWatcher::directoryChanged,&debounce_,qOverload<>(&QTimer::start));
 }
#ifdef Q_OS_LINUX
 // A colour-scheme switch through the desktop's settings reaches the portal;
 // re-read the panel inputs then too.
 QDBusConnection::sessionBus().connect("org.freedesktop.portal.Desktop","/org/freedesktop/portal/desktop","org.freedesktop.portal.Settings","SettingChanged",&debounce_,SLOT(start()));
 // Cinnamon's XApp portal does not serve org.cinnamon.theme, so a desktop theme
 // chosen on its own (Themes, Advanced settings, Desktop) only shows as dconf's
 // change notice (#702). It comes from /ca/desrt/dconf/Writer/NAME, NAME being
 // the profile's user-db (usually "user"), so any writer path is accepted.
 if(desktops().contains("x-cinnamon")||desktops().contains("cinnamon"))
  QDBusConnection::sessionBus().connect(QString(),QString(),"ca.desrt.dconf.Writer","Notify",this,SLOT(dconfNotified(QString,QStringList,QString)));
#endif
 refresh();
}
void PanelTone::refresh(){
 Inputs in;in.desktop=qEnvironmentVariable("XDG_CURRENT_DESKTOP");
 const auto names=desktops();
 if(names.contains("kde")){
  in.plasmarc=firstSetting("plasmarc","Theme","name");
  in.kdeglobals=firstSetting("kdeglobals","Colors:Header","BackgroundNormal");
  if(in.kdeglobals.isEmpty())in.kdeglobals=firstSetting("kdeglobals","Colors:Window","BackgroundNormal");
  in.styleColors=readSmall(QStandardPaths::locate(QStandardPaths::GenericDataLocation,"plasma/desktoptheme/"+plasmaStyle()+"/colors"));
 }
 if(names.contains("hyprland")){
  const auto theme=omarchyCurrent()+"/theme/";
  in.omarchyShell={readSmall(QDir::homePath()+"/.config/omarchy/shell.toml"),readSmall(theme+"shell.toml")};
  in.omarchyColors=readSmall(theme+"colors.toml");
 }
 if(!names.contains("x-cinnamon")&&!names.contains("cinnamon")){settle(in);return;}
 auto* process=new QProcess(this);process->setProcessChannelMode(QProcess::SeparateChannels);process->setStandardErrorFile(QProcess::nullDevice());
 connect(process,&QProcess::finished,this,[this,process,in]()mutable{
  in.cinnamonTheme=QString::fromUtf8(process->readAllStandardOutput().left(512)).trimmed().remove('\'');process->deleteLater();settle(in);
 });
 connect(process,&QProcess::errorOccurred,this,[this,process,in](QProcess::ProcessError error){if(error==QProcess::FailedToStart){process->deleteLater();settle(in);}});
 QTimer::singleShot(3000,process,[process]{if(process->state()!=QProcess::NotRunning)process->kill();});
 // The host's gsettings, with the host's GLib (#326).
 process->setProcessEnvironment(host::environment());
 terminateWithParent(*process);
 process->start("gsettings",{"get","org.cinnamon.theme","name"});
}
bool PanelTone::cinnamonThemeChanged(const QString& prefix,const QStringList& changes){
 static const QString theme=QStringLiteral("/org/cinnamon/theme/");
 // Each change is a path under the prefix: a key, or a directory (ending in
 // "/") that may lie above the theme schema, as a reset of /org/cinnamon/ does.
 for(const auto& change:changes.isEmpty()?QStringList{QString()}:changes){
  const auto path=prefix+change;
  if(path.startsWith(theme)||(path.endsWith('/')&&theme.startsWith(path)))return true;
 }
 return false;
}
void PanelTone::dconfNotified(const QString& prefix,const QStringList& changes,const QString&){
 if(cinnamonThemeChanged(prefix,changes))debounce_.start();
}
QString PanelTone::plasmaStyle(){
 const auto name=iniValue(firstSetting("plasmarc","Theme","name"),"Theme","name");
 return name.isEmpty()||name.contains('/')||name.contains("..")?QStringLiteral("default"):name;
}
void PanelTone::settle(const Inputs& in){
 const auto [light,source]=decide(in);
 if(light==light_&&source==source_)return;
 light_=light;source_=source;emit changed();
}
}
