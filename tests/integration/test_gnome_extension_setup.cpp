#include "platform/gnome/GnomeExtensionSetup.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>
#include <unistd.h>
using namespace putgd::gnome;

// Every path here works on private directories and an in-memory gsettings: no
// Shell, no dconf, no user files.
class GnomeExtensionSetupTest final:public QObject {
 Q_OBJECT
 struct Fixture {
  QTemporaryDir root;
  QHash<QString,QString> settings;
  QStringList writes;
  ShellFacts shell;
  bool confirmed=true;
  QList<QProcessEnvironment> environments;
  ProcessResult lockedReply;
  bool locked=false;
  SetupInputs inputs(const QString& bundled={},int packaged=19){
   SetupInputs value;
   value.settingsConfirmed=confirmed;
   return attach(value,bundled,packaged);
  }
  // Fake files, Shell and gsettings around inputs built elsewhere; every gsettings
  // call's environment is kept.
  SetupInputs attach(SetupInputs value,const QString& bundled={},int packaged=19){
   value.dataHome=root.filePath("home/.local/share");
   value.dataDirs={root.filePath("system")};
   value.bundledDir=bundled;
   value.packagedVersion=packaged;
   value.shell=[this]{return shell;};
   value.gsettings=[this](const QProcessEnvironment& environment,const QStringList& args)->ProcessResult{
    environments.append(environment);
    if(args.value(0)=="get")return {true,0,settings.value(args.value(2))+"\n",{}};
    if(args.value(0)=="writable")return {true,0,locked?"false\n":"true\n",{}};
    if(args.value(0)=="set"){writes.append(args.value(2)+"="+args.value(3));settings.insert(args.value(2),args.value(3));return {true,0,{},{}};}
    return {};
   };
   return value;
  }
  Fixture(){
   settings.insert("enabled-extensions","@as []");settings.insert("disabled-extensions","@as []");settings.insert("disable-user-extensions","false");settings.insert("allow-extension-installation","true");
   shell.version="50.1";
  }
 };
 static void write(const QString& path,const QByteArray& bytes){QDir().mkpath(QFileInfo(path).path());QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));file.write(bytes);}
 static QString bundle(Fixture& f,int version=19,const QByteArray& code="// v"){
  const auto dir=f.root.filePath("appimage/usr/share/gnome-shell/extensions/putgd@put.gd");
  write(dir+"/metadata.json",QStringLiteral("{\"uuid\":\"putgd@put.gd\",\"version\":%1}").arg(version).toUtf8());
  write(dir+"/extension.js",code);
  return dir;
 }
 static void system(Fixture& f,int version=19){
  const auto dir=f.root.filePath("system/gnome-shell/extensions/putgd@put.gd");
  write(dir+"/metadata.json",QStringLiteral("{\"uuid\":\"putgd@put.gd\",\"version\":%1}").arg(version).toUtf8());
  write(dir+"/extension.js","// system");
 }
 static QString userDir(Fixture& f){return f.root.filePath("home/.local/share/gnome-shell/extensions/putgd@put.gd");}
 // A name installCopy gives a staging ("new") or retired ("old") directory.
 static QString staged(const char* kind,char fill){return QStringLiteral(".putgd-extension-%1-%2").arg(QLatin1String(kind),QString(32,QLatin1Char(fill)));}
private slots:
 void gvariantList(){
  QCOMPARE(*parseStringList("@as []"),QStringList{});
  QCOMPARE(*parseStringList("[]"),QStringList{});
  QCOMPARE(*parseStringList("['a@b', 'c@d']"),(QStringList{"a@b","c@d"}));
  QCOMPARE(*parseStringList("['it\\'s', \"say \\\"hi\\\"\"]"),(QStringList{"it's","say \"hi\""}));
  QVERIFY(!parseStringList("not a list"));QVERIFY(!parseStringList("['unterminated"));QVERIFY(!parseStringList("['a',]"));
  QCOMPARE(*appendToStringList("@as []","x@y"),QString("['x@y']"));
  QCOMPARE(*appendToStringList("['a@b', 'c@d']","x@y"),QString("['a@b', 'c@d', 'x@y']"));
 }
 void enablesOnGnome50AndWaitsForLogin(){
  Fixture f;system(f);
  const auto s=runExtensionSetup(f.inputs());
  QCOMPARE(s.state,QString("login_required"));QCOMPARE(s.message,QString("Log out and back in once to finish setting up put.gd."));
  QCOMPARE(f.writes,QStringList{"enabled-extensions=['putgd@put.gd']"});
 }
 void preservesExistingListExactly(){
  Fixture f;system(f);f.settings["enabled-extensions"]="['ding@rastersoft.com', 'user-theme@gnome.org', 'weird\\'id@x']";
  runExtensionSetup(f.inputs());
  QCOMPARE(f.writes,QStringList{"enabled-extensions=['ding@rastersoft.com', 'user-theme@gnome.org', 'weird\\'id@x', 'putgd@put.gd']"});
 }
 // #2307: gsettings with a private HOME, XDG_CONFIG_HOME or XDG_RUNTIME_DIR reads
 // another dconf database but writes the session's. Writing that list back turned
 // AppIndicator off. Every gsettings call runs with dconf-service's own values.
 void gsettingsRunsWithDconfServiceValues(){
  QProcessEnvironment resident;
  for(const auto* name:{"HOME","XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_RUNTIME_DIR","XDG_DATA_DIRS","XDG_CONFIG_DIRS","DCONF_PROFILE"})
   resident.insert(QString::fromLatin1(name),QStringLiteral("/private/%1").arg(QString::fromLatin1(name)));
  resident.insert("PATH","/usr/bin");resident.insert("LANG","C.UTF-8");
  QProcessEnvironment service;
  service.insert("HOME","/home/user");service.insert("XDG_RUNTIME_DIR","/run/user/1000");service.insert("XDG_DATA_DIRS","/usr/local/share:/usr/share");
  service.insert("PATH","/elsewhere");
  const auto built=setupInputs(resident,std::nullopt,service);
  QVERIFY(built.settingsConfirmed);
  Fixture f;system(f);f.settings["enabled-extensions"]="['background-logo@fedorahosted.org']";
  runExtensionSetup(f.attach(built));
  QCOMPARE(f.writes,QStringList{"enabled-extensions=['background-logo@fedorahosted.org', 'putgd@put.gd']"});
  QVERIFY(!f.environments.isEmpty());
  for(const auto& used:f.environments){
   QCOMPARE(used.value("HOME"),QString("/home/user"));QCOMPARE(used.value("XDG_RUNTIME_DIR"),QString("/run/user/1000"));
   QCOMPARE(used.value("XDG_DATA_DIRS"),QString("/usr/local/share:/usr/share"));
   for(const auto* unset:{"XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_CONFIG_DIRS","DCONF_PROFILE"})QVERIFY2(!used.contains(QString::fromLatin1(unset)),unset);
   // Only those values change: the rest is still the resident's.
   QCOMPARE(used.value("PATH"),QString("/usr/bin"));QCOMPARE(used.value("LANG"),QString("C.UTF-8"));
  }
 }
 // Extension files go where the Shell looks (the systemd manager's values, else the
 // resident's); dconf-service's values only pick the settings database.
 void extensionFilesFollowTheSessionNotDconfService(){
  QProcessEnvironment resident;resident.insert("HOME","/private/home");resident.insert("XDG_DATA_DIRS","/private/share");
  QProcessEnvironment session;session.insert("HOME","/home/user");session.insert("XDG_DATA_DIRS","/session/share");
  QProcessEnvironment service;service.insert("HOME","/home/user");service.insert("XDG_DATA_HOME","/dconf/data");service.insert("XDG_DATA_DIRS","/dconf/share");
  auto built=setupInputs(resident,session,service);
  QCOMPARE(built.dataHome,QString("/home/user/.local/share"));QCOMPARE(built.dataDirs,QStringList{"/session/share"});
  QCOMPARE(built.settingsEnvironment.value("XDG_DATA_HOME"),QString("/dconf/data"));QCOMPARE(built.settingsEnvironment.value("XDG_DATA_DIRS"),QString("/dconf/share"));
  built=setupInputs(resident,std::nullopt,service);
  QCOMPARE(built.dataHome,QString("/private/home/.local/share"));QCOMPARE(built.dataDirs,QStringList{"/private/share"});
 }
 // A restart between the lookups would pair one service's name with another's process.
 void dconfServiceOwnerMustNotChange(){
  QStringList owners{":1.5",":1.5"};
  DconfServiceLookup lookup;
  lookup.owner=[&owners]{return owners.isEmpty()?QString():owners.takeFirst();};
  lookup.pid=[](const QString& name)->std::optional<uint>{return name==":1.5"?std::optional<uint>(41):std::nullopt;};
  lookup.uid=[](const QString&)->std::optional<uint>{return uint(::getuid());};
  lookup.environ=[](uint pid)->std::optional<QByteArray>{return pid==41?std::optional<QByteArray>(QByteArray("HOME=/home/user\0XDG_RUNTIME_DIR=/run/user/1000\0",47)):std::nullopt;};
  const auto found=dconfServiceEnvironment(lookup);
  QVERIFY(found);QCOMPARE(found->value("HOME"),QString("/home/user"));QCOMPARE(found->value("XDG_RUNTIME_DIR"),QString("/run/user/1000"));
  owners={":1.5",":1.9"};
  const auto changed=dconfServiceEnvironment(lookup);
  QVERIFY(!changed);
  Fixture f;system(f);f.settings["enabled-extensions"]="['background-logo@fedorahosted.org']";
  QCOMPARE(runExtensionSetup(f.attach(setupInputs({},std::nullopt,changed))).state,QString("settings_unavailable"));QVERIFY(f.writes.isEmpty());
  owners={":1.5",":1.5"};lookup.uid=[](const QString&)->std::optional<uint>{return uint(::getuid())+1;};
  QVERIFY(!dconfServiceEnvironment(lookup));
 }
 void noWriteWithoutDconfServiceValues(){
  QProcessEnvironment resident;resident.insert("HOME","/private/home");resident.insert("XDG_CONFIG_HOME","/private/config");
  const auto built=setupInputs(resident,std::nullopt,std::nullopt);
  QVERIFY(!built.settingsConfirmed);QCOMPARE(built.settingsEnvironment,resident);
  Fixture f;system(f);f.settings["enabled-extensions"]="['background-logo@fedorahosted.org']";
  const auto s=runExtensionSetup(f.attach(built));
  QCOMPARE(s.state,QString("settings_unavailable"));QVERIFY(s.message.contains("settings database"));QVERIFY(f.writes.isEmpty());
  Fixture g;const auto dir=bundle(g);runExtensionSetup(g.inputs(dir));g.writes.clear();
  g.settings["enabled-extensions"]="['appindicatorsupport@rgcjonas.gmail.com', 'putgd@put.gd']";
  QCOMPARE(removeOwnedUserCopy(g.attach(built)).state,QString("settings_unavailable"));
  QVERIFY(g.writes.isEmpty());QVERIFY(QFile::exists(userDir(g)+"/extension.js"));
  // A read without put.gd's entry may be the private defaults: the copy stays too.
  g.settings["enabled-extensions"]="@as []";
  QCOMPARE(removeOwnedUserCopy(g.attach(built)).state,QString("settings_unavailable"));
  QVERIFY(g.writes.isEmpty());QVERIFY(QFile::exists(userDir(g)+"/extension.js"));
 }
 // Entries the Shell doesn't list (not installed, refused) stay in what put.gd writes.
 void confirmedSettingsKeepEveryOtherEntry(){
  Fixture f;system(f);f.settings["enabled-extensions"]="['not-installed@example.org', 'appindicatorsupport@rgcjonas.gmail.com']";
  runExtensionSetup(f.inputs());
  QCOMPARE(f.writes,QStringList{"enabled-extensions=['not-installed@example.org', 'appindicatorsupport@rgcjonas.gmail.com', 'putgd@put.gd']"});
  Fixture g;const auto dir=bundle(g);runExtensionSetup(g.inputs(dir));g.writes.clear();
  g.settings["enabled-extensions"]="['not-installed@example.org', 'putgd@put.gd']";
  QCOMPARE(removeOwnedUserCopy(g.inputs()).state,QString("ready"));
  QCOMPARE(g.writes,QStringList{"enabled-extensions=['not-installed@example.org']"});QVERIFY(!QFileInfo::exists(userDir(g)));
 }
 void disabledByUserIsRespected(){
  Fixture f;system(f);f.settings["disabled-extensions"]="['putgd@put.gd']";
  const auto s=runExtensionSetup(f.inputs());QCOMPARE(s.state,QString("disabled_by_user"));QVERIFY(f.writes.isEmpty());
 }
 void foreignCopyIsLeftAlone(){
  Fixture f;write(userDir(f)+"/extension.js","// mine");write(userDir(f)+"/metadata.json","{\"uuid\":\"putgd@put.gd\",\"version\":5}");
  const auto dir=bundle(f);const auto s=runExtensionSetup(f.inputs(dir));
  QCOMPARE(s.state,QString("foreign_user_copy"));QVERIFY(s.message.contains(userDir(f)));
  QFile js(userDir(f)+"/extension.js");QVERIFY(js.open(QIODevice::ReadOnly));QCOMPARE(js.readAll(),QByteArray("// mine"));
  QVERIFY(f.writes.isEmpty());
 }
 // The same version with any bundled file changed refreshes the copy: a catalog-only change touches strings.js alone.
 void changedBundleFileRefreshesTheCopy(){
  Fixture f;const auto dir=bundle(f);write(dir+"/strings.js","export const STRINGS = {a: 'old'};");runExtensionSetup(f.inputs(dir));
  const auto read=[&](const QString& name){QFile file(userDir(f)+"/"+name);return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();};
  QCOMPARE(read("strings.js"),QByteArray("export const STRINGS = {a: 'old'};"));
  write(dir+"/strings.js","export const STRINGS = {a: 'new'};");
  runExtensionSetup(f.inputs(dir));
  QCOMPARE(read("strings.js"),QByteArray("export const STRINGS = {a: 'new'};"));QCOMPARE(read("extension.js"),QByteArray("// v"));
  // metadata.json alone, at the same version.
  write(dir+"/metadata.json","{\"uuid\":\"putgd@put.gd\",\"version\":19,\"name\":\"put.gd\"}");
  runExtensionSetup(f.inputs(dir));
  QVERIFY(read("metadata.json").contains("\"name\""));
  // A file the bundle gained.
  write(dir+"/stylesheet.css","/* new */");
  runExtensionSetup(f.inputs(dir));
  QCOMPARE(read("stylesheet.css"),QByteArray("/* new */"));
  // Nothing changed: nothing is copied again.
  const auto before=QFileInfo(userDir(f)+"/strings.js").lastModified();
  runExtensionSetup(f.inputs(dir));
  QCOMPARE(QFileInfo(userDir(f)+"/strings.js").lastModified(),before);
 }
 void editedOwnedCopyCountsAsForeign(){
  Fixture f;const auto dir=bundle(f);runExtensionSetup(f.inputs(dir));f.writes.clear();
  write(userDir(f)+"/extension.js","// edited by hand");
  const auto s=runExtensionSetup(f.inputs(dir));QCOMPARE(s.state,QString("foreign_user_copy"));
  QFile js(userDir(f)+"/extension.js");QVERIFY(js.open(QIODevice::ReadOnly));QCOMPARE(js.readAll(),QByteArray("// edited by hand"));
 }
 void markerWithPathsIsForeign(){
  Fixture f;const auto dir=bundle(f);runExtensionSetup(f.inputs(dir));
  write(userDir(f)+"/.putgd-managed",QJsonDocument(QJsonObject{{"managedBy","put.gd"},{"files",QJsonObject{{"../outside","x"}}}}).toJson());
  QCOMPARE(runExtensionSetup(f.inputs(dir)).state,QString("foreign_user_copy"));
 }
 void extraFileMakesCopyForeign(){
  Fixture f;const auto dir=bundle(f);runExtensionSetup(f.inputs(dir));write(userDir(f)+"/notes.txt","mine");
  QCOMPARE(runExtensionSetup(f.inputs(dir)).state,QString("foreign_user_copy"));
  QVERIFY(QFile::exists(userDir(f)+"/notes.txt"));
 }
 void stagingCleanupLeavesAnythingUncertain(){
  Fixture f;const auto dir=bundle(f);const QString parent=f.root.filePath("home/.local/share/gnome-shell/");
  // Matches the old wide glob, but isn't a name put.gd makes.
  const QStringList otherNames{".putgd-extension-backup",staged("new",'b')+"x",staged("new",'B'),".putgd-extension-old-short"};
  for(const auto& name:otherNames)write(parent+name+"/extension.js","mine");
  // Put.gd's exact name, with contents put.gd wouldn't have left.
  const QString extra=parent+staged("new",'c');write(extra+"/extension.js","mine");write(extra+"/notes.txt","mine");
  const QString nested=parent+staged("old",'d');write(nested+"/extension.js","mine");write(nested+"/sub/file","mine");
  const QString linkedFile=parent+staged("new",'e');write(f.root.filePath("elsewhere.txt"),"mine");QDir().mkpath(linkedFile);QVERIFY(QFile::link(f.root.filePath("elsewhere.txt"),linkedFile+"/extension.js"));
  runExtensionSetup(f.inputs(dir));
  for(const auto& name:otherNames)QVERIFY2(QFile::exists(parent+name+"/extension.js"),qPrintable(name));
  QVERIFY(QFile::exists(extra+"/extension.js"));QVERIFY(QFile::exists(extra+"/notes.txt"));
  QVERIFY(QFile::exists(nested+"/extension.js"));QVERIFY(QFile::exists(nested+"/sub/file"));
  QVERIFY(QFileInfo(linkedFile+"/extension.js").isSymLink());QVERIFY(QFile::exists(f.root.filePath("elsewhere.txt")));
 }
 void stagingCleanupDoesNotFollowASymlink(){
  Fixture f;const auto dir=bundle(f);const QString parent=f.root.filePath("home/.local/share/gnome-shell/");
  const QString target=f.root.filePath("target");write(target+"/extension.js","mine");write(target+"/.hidden","mine");
  const QString link=parent+staged("old",'f');QDir().mkpath(parent);QVERIFY(QFile::link(target,link));
  runExtensionSetup(f.inputs(dir));
  QVERIFY(QFileInfo(link).isSymLink());QVERIFY(QFile::exists(target+"/extension.js"));QVERIFY(QFile::exists(target+"/.hidden"));
 }
 void removeLeavesForeignCopy(){
  Fixture f;write(userDir(f)+"/metadata.json","{}");const auto s=removeOwnedUserCopy(f.inputs());
  QCOMPARE(s.state,QString("foreign_user_copy"));QVERIFY(QFile::exists(userDir(f)+"/metadata.json"));
 }
};
QTEST_GUILESS_MAIN(GnomeExtensionSetupTest)
#include "test_gnome_extension_setup.moc"
