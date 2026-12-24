#include "PanelTone.h"
#include "ChildProcess.h"
#include "Theme.h"
#include "core/HostEnvironment.h"
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <functional>
#include <memory>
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
// One key of one [section] in Omarchy's TOML files ("" before the first), quoted or bare.
QString tomlValue(const QString& text,const QString& section,const QString& key){
 static const QRegularExpression heading(R"(^\s*\[([\w-]+)\])"),entry(R"re(^\s*([\w-]+)\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"']+)))re");
 QString inside,value;
 for(const auto& line:text.split('\n')){
  if(const auto match=heading.match(line);match.hasMatch()){inside=match.captured(1);continue;}
  if(const auto match=entry.match(line);match.hasMatch()&&inside==section&&match.captured(1)==key)value=match.captured(2)+match.captured(3)+match.captured(4);
 }
 return value;
}
// Whether Omarchy's bar is light, as its Color.qml reads the files: the user's shell.toml wins over the
// theme's, and a colour there can be a name from the theme's palette. Without one the bar has the background.
bool lightOmarchyBar(const QStringList& shells,const QString& palette){
 QString bar;for(const auto& shell:shells)if(bar.isEmpty())bar=tomlValue(shell,"bar","background");
 const auto first=[&](const QStringList& keys){for(const auto& key:keys)if(const auto value=tomlValue(palette,{},key);!value.isEmpty())return value;return QString();};
 const auto name=bar.toLower();
 if(name=="foreground"||name=="text")bar=first({"foreground","color7"});
 else if(name=="accent")bar=first({"accent","color4"});
 else if(name=="urgent")bar=first({"red","color1"});
 else if(name=="muted")bar=first({"muted","color8","foreground"});
 else if(!bar.startsWith('#'))bar=first({"background","color0"});
 const QColor colour(bar.left(7));
 return colour.isValid()&&lightColour(colour);
}
// A colour as GTK's style sheets write it: a hex value, rgb(), rgba(), a name of CSS, or a @name from COLOURS, also in alpha().
QColor cssColour(const QString& text,const QHash<QString,QString>& colours,int depth=0){
 static const QRegularExpression alpha(R"(^alpha\(\s*(.+?)\s*,\s*([\d.]+)\s*\)$)"),rgb(R"(^rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*(?:,\s*([\d.]+)\s*)?\)$)"),hex("^#([0-9a-fA-F]{6})([0-9a-fA-F]{2})$");
 if(depth>8)return {};
 const auto value=text.trimmed();
 if(value.startsWith('@'))return cssColour(colours.value(value.mid(1)),colours,depth+1);
 if(const auto match=alpha.match(value);match.hasMatch()){
  auto colour=cssColour(match.captured(1),colours,depth+1);
  if(colour.isValid())colour.setAlphaF(float(qBound(0.0,colour.alphaF()*match.captured(2).toDouble(),1.0)));
  return colour;
 }
 if(const auto match=rgb.match(value);match.hasMatch()){
  QColor colour(match.captured(1).toInt(),match.captured(2).toInt(),match.captured(3).toInt());
  if(colour.isValid()&&match.hasCaptured(4))colour.setAlphaF(float(qBound(0.0,match.captured(4).toDouble(),1.0)));
  return colour;
 }
 if(const auto match=hex.match(value);match.hasMatch())return QColor("#"+match.captured(2)+match.captured(1));
 return QColor(value);
}
// Whether Waybar's bar is light behind the tray: the tray's own background, or else the bar's. One that lets more
// than half of the wallpaper through, a gradient or none says nothing.
std::optional<bool> lightWaybar(QString style){
 static const QRegularExpression definition(R"(@define-color\s+([\w-]+)\s+([^;]+);)"),rule(R"(([^{};]+)\{([^{}]*)\})");
 QHash<QString,QString> colours;QString tray,bar;
 for(const auto& match:definition.globalMatch(style))colours[match.captured(1)]=match.captured(2);
 style.remove(definition);
 for(const auto& match:rule.globalMatch(style)){
  QString background;
  for(const auto& line:match.captured(2).split(';'))if(const auto key=line.section(':',0,0).trimmed();key=="background"||key=="background-color")background=line.section(':',1).trimmed();
  if(background.isEmpty())continue;
  for(const auto& selector:match.captured(1).split(',')){if(selector.trimmed()=="#tray")tray=background;if(selector.trimmed()=="window#waybar")bar=background;}
 }
 for(const auto& background:{tray,bar})if(const auto colour=cssColour(background,colours);colour.isValid()&&colour.alphaF()>=.5)return lightColour(colour);
 return {};
}
// "r,g,b" as KDE colour schemes write it.
std::optional<bool> lightColour(const QString& value){
 const auto parts=value.split(',');if(parts.size()<3)return {};
 int rgb[3];for(int i=0;i<3;++i){bool ok=false;rgb[i]=parts[i].trimmed().toInt(&ok);if(!ok||rgb[i]<0||rgb[i]>255)return {};}
 return lightColour(QColor(rgb[0],rgb[1],rgb[2]));
}
// Regular files only: a style sheet can name any path, and a pipe or a device has no end.
QString readSmall(const QString& path){QFile file(path);return QFileInfo(path).isFile()&&file.size()<(1<<20)&&file.open(QIODevice::ReadOnly)?QString::fromUtf8(file.read(1<<20)):QString();}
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
// The user's own colours for Omarchy's shell, which it reads again when they change.
QString omarchyShell(){return QDir::homePath()+"/.config/omarchy/shell.toml";}
// Omarchy puts the theme in use here, and replaces the "theme" folder in it when another is chosen.
QString omarchyCurrent(){return QDir::homePath()+"/.local/state/omarchy/current";}
// Waybar's style sheet, looked for where Waybar looks, with the files it imports in place. FILES gets all of them.
QString waybarStyle(const QString& path,QStringList& files){
 static const QRegularExpression comment(R"(/\*.*?\*/)",QRegularExpression::DotMatchesEverythingOption),imported(R"re(@import\s+(?:url\(\s*)?["']?([^"'();]+)["']?\s*\)?\s*;)re");
 if(files.contains(path)||files.size()>=16)return {};
 files.append(path);
 auto text=readSmall(path);text.remove(comment);
 QString whole;qsizetype from=0;
 for(const auto& match:imported.globalMatch(text)){
  auto target=match.captured(1).trimmed();
  if(target.startsWith("file:"))target=QUrl(target).toLocalFile();
  whole+=text.mid(from,match.capturedStart()-from)+waybarStyle(QDir::cleanPath(QFileInfo(path).dir().absoluteFilePath(target)),files);
  from=match.capturedEnd();
 }
 return whole+text.mid(from);
}
QStringList waybarFolders(){
 QStringList folders{QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)+"/waybar",QDir::homePath()+"/.config/waybar",QDir::homePath()+"/waybar","/etc/xdg/waybar"};
 folders.removeDuplicates();return folders;
}
QStringList desktops(){return qEnvironmentVariable("XDG_CURRENT_DESKTOP").toLower().split(':',Qt::SkipEmptyParts);}
bool dconfTouches(const QString& prefix,const QStringList& changes,const QString& target){
 for(const auto& change:changes.isEmpty()?QStringList{QString()}:changes){
  const auto path=prefix+change;
  if((target.endsWith('/')?path.startsWith(target):path==target)||(path.endsWith('/')&&target.startsWith(path)))return true;
 }
 return false;
}
void readGSettings(QObject* owner,const QProcessEnvironment& env,const QStringList& args,std::function<void(QString)> done){
 auto* process=new QProcess(owner);process->setProcessChannelMode(QProcess::SeparateChannels);process->setStandardErrorFile(QProcess::nullDevice());
 QObject::connect(process,&QProcess::finished,owner,[process,done](int code,QProcess::ExitStatus status){
  const auto out=status==QProcess::NormalExit&&code==0?QString::fromUtf8(process->readAllStandardOutput().left(512)).trimmed().remove('\''):QString();
  process->deleteLater();done(out);
 });
 QObject::connect(process,&QProcess::errorOccurred,owner,[process,done](QProcess::ProcessError error){if(error==QProcess::FailedToStart){process->deleteLater();done({});}});
 QTimer::singleShot(3000,process,[process]{if(process->state()!=QProcess::NotRunning)process->kill();});
 process->setProcessEnvironment(env);terminateWithParent(*process);process->start("gsettings",args);
}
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
 if(names.contains("budgie")){
  // Budgie's built-in theme draws #161616 except HighContrast (white); with it
  // off, budgie-panel binds dark-theme to gtk-application-prefer-dark-theme.
  if(in.budgieBuiltin=="true")
   return in.gtkTheme.isEmpty()?std::pair<bool,QString>{false,"default"}:std::pair<bool,QString>{in.gtkTheme=="HighContrast","budgie-theme"};
  if(in.budgieBuiltin=="false"&&!in.gtkTheme.isEmpty()){
   if(in.gtkTheme=="HighContrast")return {true,"budgie-theme"};
   if(in.budgieDark=="true")return {false,"budgie-theme"};
   if(in.budgieDark=="false"){const auto theme=in.gtkTheme.toLower();return {!theme.contains("dark")&&theme!="highcontrastinverse","budgie-theme"};}
  }
  return {false,"default"};
 }
 if(names.contains("hyprland")){
  if(!in.omarchyColors.isEmpty())return {lightOmarchyBar(in.omarchyShell,in.omarchyColors),"omarchy-theme"};
  if(const auto light=lightWaybar(in.waybarStyle))return {*light,"waybar-style"};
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
 if(desktops().contains("hyprland")){
  if(QDir(omarchyCurrent()).exists()){watcher_.addPath(omarchyCurrent());watcher_.addPath(QFileInfo(omarchyShell()).path());}
  connect(&watcher_,&QFileSystemWatcher::directoryChanged,&debounce_,qOverload<>(&QTimer::start));
  connect(&watcher_,&QFileSystemWatcher::fileChanged,&debounce_,qOverload<>(&QTimer::start));
 }
#ifdef Q_OS_LINUX
 // A colour-scheme switch through the desktop's settings reaches the portal;
 // re-read the panel inputs then too.
 QDBusConnection::sessionBus().connect("org.freedesktop.portal.Desktop","/org/freedesktop/portal/desktop","org.freedesktop.portal.Settings","SettingChanged",&debounce_,SLOT(start()));
 // Cinnamon's XApp portal does not serve org.cinnamon.theme, so a desktop theme
 // chosen on its own (Themes, Advanced settings, Desktop) only shows as dconf's
 // change notice (#702). It comes from /ca/desrt/dconf/Writer/NAME, NAME being
 // the profile's user-db (usually "user"), so any writer path is accepted.
 if(desktops().contains("x-cinnamon")||desktops().contains("cinnamon")||desktops().contains("budgie"))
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
  // The folder's watch doesn't see a write into the file, and a replaced file loses its own watch.
  if(QFile::exists(omarchyShell())&&!watcher_.files().contains(omarchyShell()))watcher_.addPath(omarchyShell());
  in.omarchyShell={readSmall(omarchyShell()),readSmall(theme+"shell.toml")};
  in.omarchyColors=readSmall(theme+"colors.toml");
  if(!QDir(omarchyCurrent()).exists()){
   QStringList files,paths;
   for(const auto& folder:waybarFolders()){paths<<folder;if(files.isEmpty()&&QFile::exists(folder+"/style.css"))in.waybarStyle=waybarStyle(folder+"/style.css",files);}
   // Where Waybar's own folder would be: it can be made later, or replaced as a whole.
   paths<<QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)<<QDir::homePath()+"/.config";
   // Watched anew each time: a replaced file, or a link that now leads elsewhere, has lost its watch. The folders tell of both.
   for(const auto& file:files)paths<<file<<QFileInfo(file).path();
   paths.removeDuplicates();
   if(const auto old=watcher_.files()+watcher_.directories();!old.isEmpty())watcher_.removePaths(old);
   for(const auto& path:paths)if(QFile::exists(path))watcher_.addPath(path);
  }
 }
 const auto gen=++generation_;
 if(!names.contains("kde")&&(names.contains("x-cinnamon")||names.contains("cinnamon"))){
  // The host's gsettings, with the host's GLib (#326).
  readGSettings(this,host::environment(),{"get","org.cinnamon.theme","name"},[this,in,gen](QString value)mutable{if(gen==generation_){in.cinnamonTheme=std::move(value);settle(in);}});
  return;
 }
 if(!names.contains("kde")&&names.contains("budgie")){
  auto env=host::environment();
  if(const auto cfg=env.value("XDG_CONFIG_HOME");!cfg.isEmpty()&&!QFile::exists(cfg+"/dconf/user"))env.remove("XDG_CONFIG_HOME");
  auto state=std::make_shared<std::pair<Inputs,int>>(std::move(in),3);
  auto take=[this,state,gen](QString Inputs::* field){
   return [this,state,gen,field](QString value){if(gen==generation_){state->first.*field=std::move(value);if(--state->second==0)settle(state->first);}};
  };
  readGSettings(this,env,{"get","com.solus-project.budgie-panel","builtin-theme"},take(&Inputs::budgieBuiltin));
  readGSettings(this,env,{"get","com.solus-project.budgie-panel","dark-theme"},take(&Inputs::budgieDark));
  readGSettings(this,env,{"get","org.gnome.desktop.interface","gtk-theme"},take(&Inputs::gtkTheme));
  return;
 }
 settle(in);
}
bool PanelTone::cinnamonThemeChanged(const QString& prefix,const QStringList& changes){return dconfTouches(prefix,changes,QStringLiteral("/org/cinnamon/theme/"));}
bool PanelTone::budgieThemeChanged(const QString& prefix,const QStringList& changes){
 for(const char* key:{"/com/solus-project/budgie-panel/builtin-theme","/com/solus-project/budgie-panel/dark-theme","/org/gnome/desktop/interface/gtk-theme"})
  if(dconfTouches(prefix,changes,QString::fromLatin1(key)))return true;
 return false;
}
void PanelTone::dconfNotified(const QString& prefix,const QStringList& changes,const QString&){
 const auto names=desktops();
 if(names.contains("x-cinnamon")||names.contains("cinnamon")?cinnamonThemeChanged(prefix,changes):names.contains("budgie")&&budgieThemeChanged(prefix,changes))debounce_.start();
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
