#include "app/CommandLineTools.h"
#include "app/FileManagerIntegration.h"
#include "app/AppImageWatch.h"
#include "app/FileManagerWatch.h"
#include "filemanager/encrypted-entry.h"
#include "fixtures/ElfImage.h"
#include "fixtures/Waits.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstring>
using namespace putgd;
namespace {
constexpr auto programMode=QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner|QFile::ReadGroup|QFile::ExeGroup|QFile::ReadOther|QFile::ExeOther;
constexpr auto dataMode=QFile::ReadOwner|QFile::WriteOwner|QFile::ReadGroup|QFile::ReadOther;
const QString script=QStringLiteral("Upload with put.gd");
const QString encryptedScript=QStringLiteral("Upload encrypted with put.gd"); // #2119
QByteArray readAll(const QString& path) {QFile file(path);return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray{};}
void write(const QString& path,const QByteArray& bytes,QFile::Permissions mode=dataMode) {
 QVERIFY(QDir().mkpath(QFileInfo(path).path()));
 QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(bytes);file.close();
 QVERIFY(file.setPermissions(mode));
}
using putgd::test::elfImage;
const QByteArray updateInformation="zsync|https://app.put.gd/dl/nightly/appimage.zsync";
// A package's menu file as the DEB/RPM installs it, byte for byte (#2132).
QByteArray packaged(const QString& relative) {return FileManagerIntegration::packagedMenu(relative);}
// Temporary XDG roots. The data root holds a space and a quote, so every
// format's quoting of the launcher path is exercised.
// Fake user-manager tools for code that runs the launcher from this process.
struct SearchPath {
 QByteArray previous=qgetenv("PATH");
 explicit SearchPath(const QString& directory) {qputenv("PATH",directory.toUtf8()+':'+previous);}
 ~SearchPath() {qputenv("PATH",previous);}
};
struct Fixture {
 QTemporaryDir dir;
 FileManagerContext context;
 QString receipt;
 Fixture() {
  context.home=path("home");context.dataHome=path("xdg data");context.configHome=path("xdg config");
  context.dataRoot=path("put.gd's data/putgd");context.dataDirs={path("system share")};context.libraryDirs={path("system lib")};
  context.searchPath=path("bin");context.version="26.1031.1";context.iconSource=path("putgd.svg");
  context.systemLauncher=path("system bin/putgd-launcher");context.stateRoot=path("xdg state/putgd");context.systemOwner=::getuid();context.procRoot=path("proc");context.appImage=path("Applications/putgd-26.1031.1-x86_64.AppImage");
  receipt=path("receipt");
  for(const auto& directory:{context.home,context.dataHome,context.configHome,context.dataRoot,context.dataDirs[0],context.libraryDirs[0],context.searchPath,context.procRoot})QDir().mkpath(directory);
  write(context.iconSource,"<svg xmlns=\"http://www.w3.org/2000/svg\"/>\n");
  QDir().mkpath(path("Applications"));QFile::setPermissions(path("Applications"),QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
  write(context.appImage,elfImage(updateInformation),programMode);
  launcher(context.systemLauncher);
  // A user manager that knows no unit: monitor() and cleanup never reach systemd.
  write(path("bin/systemctl"),"#!/bin/sh\nprintf 'not-found\\n'\n",programMode);
 }
 QString path(const QString& relative) const {return dir.filePath(relative);}
 // A launcher that records its arguments, NUL-separated.
 void launcher(const QString& at) const {
  auto quoted=receipt;quoted.replace("'","'\\''");
  write(at,("#!/bin/sh\nprintf '%s\\0' \"$@\" >> '"+quoted+"'\n").toUtf8(),programMode);
 }
 QStringList received() const {
  auto parts=QString::fromUtf8(readAll(receipt)).split(QChar(0));
  if(!parts.isEmpty()&&parts.last().isEmpty())parts.removeLast();
  return parts;
 }
 QString ding(const QString& name=script) const {return QDir(context.home).filePath(".local/share/nautilus/scripts/"+name);}
 QString nautilus(const QString& name=script) const {return QDir(context.dataHome).filePath("nautilus/scripts/"+name);}
 QString caja(const QString& name=script) const {return QDir(context.configHome).filePath("caja/scripts/"+name);}
 QString menu(const QString& relative) const {return QDir(context.dataHome).filePath(relative);}
 QString cosmic() const {return FileManagerIntegration::cosmicPath(context);}
 void installDing() const {write(QDir(context.dataDirs[0]).filePath("gnome-shell/extensions/ding@rastersoft.com/metadata.json"),"{}\n");}
 // The package's menu file and, where it has one, its plain or encrypted sibling, as the DEB/RPM installs them.
 void package(const QString& relative,const QString& root={}) const {
  const QDir data(root.isEmpty()?context.dataDirs[0]:root);
  write(data.filePath(relative),packaged(relative));
  if(relative.startsWith("kio/"))return;
  auto sibling=relative;
  if(sibling.contains("-encrypted"))sibling.remove("-encrypted");else sibling.insert(sibling.indexOf("putgd-upload")+12,"-encrypted");
  write(data.filePath(sibling),packaged(sibling));
 }
 void installCosmic() const {write(QDir(context.dataDirs[0]).filePath("applications/com.system76.CosmicFiles.desktop"),"[Desktop Entry]\n");}
 int run(const QString& file,const QStringList& arguments,const QString& workingDirectory={},const QHash<QString,QString>& environment={}) const {
  QProcess process;auto env=QProcessEnvironment::systemEnvironment();
  env.insert("PATH",context.searchPath+":/usr/bin:/bin");env.remove("CAJA_SCRIPT_SELECTED_URIS");
  for(auto it=environment.begin();it!=environment.end();++it)env.insert(it.key(),it.value());
  process.setProcessEnvironment(env);if(!workingDirectory.isEmpty())process.setWorkingDirectory(workingDirectory);
  process.start("/bin/sh",QStringList{file}+arguments);
  if(!process.waitForFinished(20000)) {process.kill();process.waitForFinished();return -1;}
  return process.exitCode();
 }
};
const QStringList menuFiles{"kio/servicemenus/putgd-upload.desktop","nemo/actions/putgd-upload.nemo_action","Thunar/sendto/putgd-upload.desktop",
 "file-manager/actions/putgd-upload.desktop","contractor/putgd-upload.contract"};
// Upload encrypted with put.gd (#2119): KIO's is a second action in its one service menu.
const QStringList encryptedMenuFiles{"nemo/actions/putgd-upload-encrypted.nemo_action","Thunar/sendto/putgd-upload-encrypted.desktop",
 "file-manager/actions/putgd-upload-encrypted.desktop","contractor/putgd-upload-encrypted.contract"};
const QStringList allMenuFiles=menuFiles+encryptedMenuFiles;
}
class FileManagerIntegrationTest:public QObject {
 Q_OBJECT
private slots:
 void scriptsKeepArgumentBoundaries() {
  Fixture f;auto& c=f.context;c.installation="system";f.installDing();
  QVERIFY(!FileManagerIntegration::apply(c).error);
  const auto folder=f.path("folder with 'quotes'");QVERIFY(QDir().mkpath(folder));
  const QStringList names{"name with spaces.txt","it's \"quoted\".txt","-leading","${USER}.txt","$(touch pwned).txt"};
  QCOMPARE(f.run(f.ding(),names+QStringList{"/absolute/a b.txt"},folder,{{"NAUTILUS_SCRIPT_SELECTED_FILE_PATHS","/x\n/y\n"}}),0);
  QStringList expected{"--upload","--"};
  const auto real=QFileInfo(folder).canonicalFilePath();
  for(const auto& name:names)expected<<real+"/"+name;
  expected<<"/absolute/a b.txt";
  QCOMPARE(f.received(),expected);
  QVERIFY(!QFileInfo::exists(QDir(folder).filePath("pwned")));
  // Upload encrypted with put.gd (#2119): the same paths, with --encrypt before them.
  QFile::remove(f.receipt);
  QCOMPARE(f.run(f.ding(encryptedScript),names+QStringList{"/absolute/a b.txt"},folder,{{"NAUTILUS_SCRIPT_SELECTED_FILE_PATHS","/x\n/y\n"}}),0);
  expected.insert(1,"--encrypt");
  QCOMPARE(f.received(),expected);
 }
 void appImageOffRemovesOnlyOwnedFiles() {
  Fixture f;auto& c=f.context;c.installation="appimage";f.installCosmic();f.installDing();
  // Someone else's files, and a user file where put.gd would write its own.
  write(f.menu("nemo/actions/other.nemo_action"),"[Nemo Action]\n");
  write(f.menu("Thunar/sendto/putgd-upload.desktop"),"[Desktop Entry]\nName=mine\n");
  const auto unrelated=QByteArray("[\n    (name: \"Mine\", confirm: true, selection: Files, steps: [\"xdg-open %F\"]),\n]\n");
  write(f.cosmic(),unrelated);
  auto result=FileManagerIntegration::apply(c);
  QVERIFY(!result.error);QVERIFY(result.skipped.contains(f.menu("Thunar/sendto/putgd-upload.desktop")));
  QVERIFY(QFileInfo::exists(f.ding()));QVERIFY(QFileInfo::exists(f.nautilus()));
  QCOMPARE(readAll(f.cosmic()+".putgd-backup"),unrelated);
  QVERIFY(readAll(f.cosmic()).startsWith(unrelated.left(unrelated.size()-2)));
  const auto owned=result.written;
  c.enabled=false;result=FileManagerIntegration::apply(c);
  QVERIFY2(!result.error,qPrintable(result.error.message));
  for(const auto& path:owned)if(path!=f.cosmic())QVERIFY2(!QFileInfo::exists(path),qPrintable(path));
  QCOMPARE(readAll(f.cosmic()),unrelated);
  QCOMPARE(readAll(f.menu("nemo/actions/other.nemo_action")),QByteArray("[Nemo Action]\n"));
  QCOMPARE(readAll(f.menu("Thunar/sendto/putgd-upload.desktop")),QByteArray("[Desktop Entry]\nName=mine\n"));
  QVERIFY(!QFileInfo::exists(QDir(c.dataRoot).filePath("file-manager/appimage.owned")));
  // Turned back on: the files return, without a second first-run notice.
  c.enabled=true;result=FileManagerIntegration::apply(c);
  QVERIFY(!result.error);QVERIFY(!result.firstRun);QVERIFY(QFileInfo::exists(f.menu(menuFiles[0])));
 }
 // #2119: an AppImage's per-user menu file shadows the package's file of the same name, so an
 // older one hides the package's encrypted entry. The package's start moves the AppImage's exact
 // copies aside wherever it has its own, keeps them restorable, and leaves everything else.
 static QString replaced(const Fixture& f) {
  const QDir root(QDir(f.context.stateRoot).filePath("file-manager-replaced"));
  const auto stamps=root.entryList(QDir::Dirs|QDir::NoDotAndDotDot);
  return stamps.size()==1?root.filePath(stamps.first()):QString();
 }
 // A removed AppImage record leaves its files behind; their exact bytes still identify them.
 // An older AppImage's KIO service menu (only Upload with put.gd) is recognized byte for byte too.
 // #2136 R5-2: an AppImage's encrypted Nemo and FileManager-Actions entries from before their
 // visibility test are recognized byte for byte, and move aside for the package's.
 // Only an exact AppImage copy moves: an edited one, a lookalike naming the launcher in a comment,
 // a menu folder that is a link, and a package file that isn't put.gd's all leave things alone.
 void systemInstallLeavesAnythingElse() {
  const auto nemo=QStringLiteral("nemo/actions/putgd-upload.nemo_action");
  {
   Fixture f;auto& c=f.context;c.installation="appimage";QVERIFY(!FileManagerIntegration::apply(c).error);
   // Customized: still marked, still runs the launcher, one line added.
   const auto edited=readAll(f.menu(nemo))+"Quote=single\n";write(f.menu(nemo),edited);
   // A lookalike that only mentions the launcher in a comment.
   const auto lookalike="[Desktop Entry]\nX-putgd-Managed=true\n# "+FileManagerIntegration::launcherPath(c).toUtf8()+"\nName=mine\n";
   write(f.menu("Thunar/sendto/putgd-upload.desktop"),lookalike);
   for(const auto* relative:{"nemo/actions/putgd-upload.nemo_action","Thunar/sendto/putgd-upload.desktop"})f.package(relative);
   auto system=c;system.installation="system";const auto result=FileManagerIntegration::apply(system);
   QVERIFY2(!result.error,qPrintable(result.error.message));
   QCOMPARE(readAll(f.menu(nemo)),edited);QCOMPARE(readAll(f.menu("Thunar/sendto/putgd-upload.desktop")),lookalike);
   // Only the exact encrypted copies beside them moved.
   QVERIFY(!QFileInfo::exists(replaced(f)+"/data/"+nemo));QVERIFY(!QFileInfo::exists(replaced(f)+"/data/Thunar/sendto/putgd-upload.desktop"));
   QVERIFY(QFileInfo::exists(replaced(f)+"/data/nemo/actions/putgd-upload-encrypted.nemo_action"));
  }
  {
   // The user's Nemo actions folder is a link to somewhere else.
   Fixture f;auto& c=f.context;c.installation="appimage";QVERIFY(!FileManagerIntegration::apply(c).error);
   const auto elsewhere=f.path("elsewhere");QVERIFY(QDir().rename(f.menu("nemo/actions"),elsewhere));QVERIFY(QFile::link(elsewhere,f.menu("nemo/actions")));
   f.package(nemo);
   auto system=c;system.installation="system";const auto result=FileManagerIntegration::apply(system);
   QVERIFY2(!result.error,qPrintable(result.error.message));
   QVERIFY(QFileInfo::exists(elsewhere+"/putgd-upload.nemo_action"));QVERIFY(replaced(f).isEmpty());
  }
  {
   // A system file of that name that isn't put.gd's: no counterpart. The AppImage keeps writing its copy.
   Fixture f;auto& c=f.context;c.installation="appimage";
   write(QDir(c.dataDirs[0]).filePath(nemo),"[Nemo Action]\nName=Other\nExec=/usr/bin/other %F\n");
   QVERIFY(!FileManagerIntegration::apply(c).error);QVERIFY(QFileInfo::exists(f.menu(nemo)));
   auto system=c;system.installation="system";const auto result=FileManagerIntegration::apply(system);
   QVERIFY2(!result.error,qPrintable(result.error.message));QVERIFY(QFileInfo::exists(f.menu(nemo)));QVERIFY(replaced(f).isEmpty());
  }
  {
   // An XDG_DATA_DIRS entry that is the user's own folder under another name: its "system" copy is the AppImage's own file.
   Fixture f;auto& c=f.context;c.installation="appimage";QVERIFY(!FileManagerIntegration::apply(c).error);
   const auto alias=f.path("alias of data");QVERIFY(QFile::link(c.dataHome,alias));c.dataDirs={alias};
   // The AppImage doesn't skip its own file either.
   QVERIFY(!FileManagerIntegration::apply(c).skipped.contains(f.menu(nemo)));
   auto system=c;system.installation="system";const auto result=FileManagerIntegration::apply(system);
   QVERIFY2(!result.error,qPrintable(result.error.message));QVERIFY(QFileInfo::exists(f.menu(nemo)));QVERIFY(replaced(f).isEmpty());
  }
 }
 // #2132 N1: when a package arrives, the AppImage's own pass never deletes a copy changed since it wrote it: it moves it aside.
 void appImageMovesAsideItsChangedCopyInsteadOfDeleting() {
  Fixture f;auto& c=f.context;c.installation="appimage";QVERIFY(!FileManagerIntegration::apply(c).error);
  const auto nemo=QStringLiteral("nemo/actions/putgd-upload.nemo_action");
  const auto edited=readAll(f.menu(nemo))+"Quote=single\n";write(f.menu(nemo),edited);
  f.package(nemo);
  const auto result=FileManagerIntegration::apply(c);
  QVERIFY2(!result.error,qPrintable(result.error.message));QVERIFY(result.skipped.contains(f.menu(nemo)));
  QVERIFY(!QFileInfo::exists(f.menu(nemo)));QCOMPARE(readAll(replaced(f)+"/data/"+nemo),edited);
  // Turned off, an exact copy goes; a changed one is moved aside too.
  const auto thunar=QStringLiteral("Thunar/sendto/putgd-upload.desktop");const auto changed=readAll(f.menu(thunar))+"# mine\n";write(f.menu(thunar),changed);
  auto off=c;off.enabled=false;off.replacedStamp="off";QVERIFY(!FileManagerIntegration::apply(off).error);
  QVERIFY(!QFileInfo::exists(f.menu("kio/servicemenus/putgd-upload.desktop")));QVERIFY(!QFileInfo::exists(f.menu(thunar)));
  QCOMPARE(readAll(QDir(c.stateRoot).filePath("file-manager-replaced/off/data/"+thunar)),changed);
  QVERIFY(!QFileInfo::exists(QDir(c.stateRoot).filePath("file-manager-replaced/off/data/kio/servicemenus/putgd-upload.desktop")));
 }
 // #2138 L3: a current AppImage beside a package from before #2119, whose Files and Caja plugins
 // offer only Upload with put.gd: the AppImage keeps its own Upload encrypted with put.gd there,
 // and leaves it once the package is updated.
 // #2138 L3: the whole of a package from before #2119 beside a current AppImage: plain-only menu
 // files and KIO menu, plain-only plugins. Every encrypted entry stays the AppImage's.
 // #2138 L1: the folders a running resident watches: each one a pass reads, or the nearest one
 // above a missing one, never above its root; a missing root isn't watched.
 // #2138: Files loads its plugin only when it starts. While a running Files hasn't loaded the
 // package's plugin (none mapped, or the replaced file), the AppImage's Scripts entries stay.
 // #2138: a pass now also runs at every package change. A marked entry someone edited is moved
 // aside before the pass writes its own, never overwritten.
 void anEditedEntryIsMovedAsideBeforeItIsRewritten() {
  Fixture f;auto& c=f.context;c.installation="appimage";c.replacedStamp="edit";
  QVERIFY(!FileManagerIntegration::apply(c).error);
  const auto path=f.menu("nemo/actions/putgd-upload-encrypted.nemo_action");
  const auto wanted=readAll(path),edited=wanted+"# mine\n";
  write(path,edited);
  auto result=FileManagerIntegration::apply(c);
  QVERIFY2(!result.error,qPrintable(result.error.message));
  QCOMPARE(readAll(path),wanted);QVERIFY(result.written.contains(path));
  QCOMPARE(readAll(QDir(c.stateRoot).filePath("file-manager-replaced/edit/data/nemo/actions/putgd-upload-encrypted.nemo_action")),edited);
  // An exact earlier rendering is put.gd's own and is simply rewritten.
  const auto kio=f.menu("kio/servicemenus/putgd-upload.desktop");
  write(kio,FileManagerIntegration::earlierMenuForTesting(c,"kio/servicemenus/putgd-upload.desktop"),programMode);
  c.replacedStamp="earlier";result=FileManagerIntegration::apply(c);
  QVERIFY(!result.error);QVERIFY(result.written.contains(kio));
  QVERIFY(!QFileInfo::exists(QDir(c.stateRoot).filePath("file-manager-replaced/earlier")));
  // Behind a linked folder it can't be moved aside safely, so it is left as it is, not rewritten.
  Fixture g;auto& d=g.context;d.installation="appimage";
  const auto elsewhere=g.path("my actions");QVERIFY(QDir().mkpath(elsewhere));QVERIFY(QDir().mkpath(QDir(d.dataHome).filePath("nemo")));
  QVERIFY(QFile::link(elsewhere,QDir(d.dataHome).filePath("nemo/actions")));
  QVERIFY(!FileManagerIntegration::apply(d).error);
  const auto linked=g.menu("nemo/actions/putgd-upload-encrypted.nemo_action");
  const auto mine=readAll(linked)+"# mine\n";write(linked,mine);
  result=FileManagerIntegration::apply(d);
  QVERIFY2(!result.error,qPrintable(result.error.message));
  QCOMPARE(readAll(linked),mine);QVERIFY(result.skipped.contains(linked));
  QVERIFY(!QFileInfo::exists(QDir(d.stateRoot).filePath("file-manager-replaced")));
 }
 // #2138 L1: a package installed while a resident runs, into folders that didn't exist at its
 // start, and then removed: the watch says so each time, once per burst, with no restart.
 // #2132 N2: an older package's menu file (only Upload with put.gd) or a lookalike isn't the package's copy.
 // #2132 N2, L5, S5: the package's counterpart is a packaged put.gd file offering both entries, in
 // the highest-priority system folder that has the file.
 // #2132 N3: the package's DING script, recorded under another name for the same folder, is never deleted by the AppImage.
 void appImageNeverDeletesThePackagesDingScriptUnderAnotherName() {
  Fixture f;auto& c=f.context;f.installDing();
  QVERIFY(QDir().mkpath(QDir(c.home).filePath(".local/share")));
  const auto alias=f.path("home alias");QVERIFY(QFile::link(c.home,alias));
  auto image=c;image.installation="appimage";image.home=alias;
  QVERIFY(!FileManagerIntegration::apply(image).error);
  auto system=c;system.installation="system";QVERIFY(!FileManagerIntegration::apply(system).error);
  QVERIFY(readAll(f.ding()).contains("launcher='"+c.systemLauncher.toUtf8()+"'\n"));
  const auto result=FileManagerIntegration::apply(image);
  QVERIFY2(!result.error,qPrintable(result.error.message));
  QVERIFY(QFileInfo::exists(f.ding()));QVERIFY(readAll(f.ding()).contains("launcher='"+c.systemLauncher.toUtf8()+"'\n"));
 }
 // #2132 N4: a move never replaces or removes what is already at its target.
 void moveAsideNeverReplacesAnExistingBackup() {
  Fixture f;auto& c=f.context;c.installation="appimage";QVERIFY(!FileManagerIntegration::apply(c).error);
  const auto nemo=QStringLiteral("nemo/actions/putgd-upload.nemo_action");const auto mine=readAll(f.menu(nemo));
  const auto target=QDir(c.stateRoot).filePath("file-manager-replaced/fixed/data/"+nemo);write(target,"already here\n");
  f.package(nemo);
  auto system=c;system.installation="system";system.replacedStamp="fixed";
  const auto result=FileManagerIntegration::apply(system);
  QCOMPARE(result.error.code,QString("file_manager_io"));
  QCOMPARE(readAll(target),QByteArray("already here\n"));QCOMPARE(readAll(f.menu(nemo)),mine);
 }
 // #2132 S9: a moved entry comes back from its backup with its original bytes and mode.
 // #2132 S1: an edited DING script is moved aside before the package writes its own.
 void anEditedDingScriptIsMovedAsideBeforeThePackageReplacesIt() {
  Fixture f;auto& c=f.context;c.installation="appimage";f.installDing();QVERIFY(!FileManagerIntegration::apply(c).error);
  const auto edited=readAll(f.ding())+"# my change\n";write(f.ding(),edited,programMode);
  auto system=c;system.installation="system";system.replacedStamp="ding";
  const auto result=FileManagerIntegration::apply(system);
  QVERIFY2(!result.error,qPrintable(result.error.message));
  QVERIFY(readAll(f.ding()).contains("launcher='"+c.systemLauncher.toUtf8()+"'\n"));
  QCOMPARE(readAll(QDir(c.stateRoot).filePath("file-manager-replaced/ding/home/.local/share/nautilus/scripts/"+script)),edited);
  // An exact AppImage script is simply replaced, with nothing to keep.
  QVERIFY(!QFileInfo::exists(QDir(c.stateRoot).filePath("file-manager-replaced/ding/home/.local/share/nautilus/scripts/"+encryptedScript)));
 }
 // #2132 S2, L2: the AppImage is deleted right after the package started, with no AppImage pass in
 // between. Its removal (in process and the launcher's shell) leaves the package's DING scripts and
 // any edited entry, and removes only its own exact files.
 void appImageRemovalLeavesThePackagesAndEditedFiles() {
  for(const bool shell:{false,true}) {
   Fixture f;auto& c=f.context;c.installation="appimage";f.installDing();
   const SearchPath tools(c.searchPath);
   const auto result=FileManagerIntegration::apply(c);QVERIFY(!result.error);
   const auto nemo=QStringLiteral("nemo/actions/putgd-upload.nemo_action");const auto edited=readAll(f.menu(nemo))+"Quote=single\n";write(f.menu(nemo),edited);
   auto system=c;system.installation="system";QVERIFY(!FileManagerIntegration::apply(system).error);
   QVERIFY(QFile::remove(c.appImage));
   if(shell)QCOMPARE(f.run(result.launcher,{"--cleanup-if-missing"}),0);
   else QVERIFY(!FileManagerIntegration::cleanupIfMissing(c));
   QVERIFY2(readAll(f.ding()).contains("launcher='"+c.systemLauncher.toUtf8()+"'\n"),shell?"shell":"in process");
   QVERIFY(readAll(f.ding(encryptedScript)).contains("launcher='"+c.systemLauncher.toUtf8()+"'\n"));
   QCOMPARE(readAll(f.menu(nemo)),edited);
   QVERIFY(!QFileInfo::exists(f.menu("kio/servicemenus/putgd-upload.desktop")));
   QVERIFY(!QFileInfo::exists(QDir(c.dataRoot).filePath("file-manager/appimage.owned")));
  }
 }
 // #2132 S6: a retirement that fails stays recorded and succeeds on a later pass.
 // #2132 L4: an entry written under one spelling of the home folder (/home) is recognized under
 // another (/var/home): here a link to the same home.

 // #2132 R2-1: a launcher an earlier AppImage wrote, before entries carried hashes, would remove an
 // edited entry when the image goes. The package's start upgrades an exact one, keeping its paths.
 // #2132 R3-1, R3-2: the upgrade keeps the launcher's own mode, and the record's hashes are added
 // at a later start when writing them failed, once only.
 // A launcher that isn't exactly one put.gd wrote is left as it is.
 void aChangedLauncherIsLeftAlone() {
  Fixture f;auto& c=f.context;c.installation="appimage";QVERIFY(!FileManagerIntegration::apply(c).error);
  const auto launcher=FileManagerIntegration::launcherPath(c);const auto changed=FileManagerIntegration::earlierLauncherForTesting(c)+"# mine\n";
  write(launcher,changed,programMode);
  auto system=c;system.installation="system";QVERIFY(!FileManagerIntegration::apply(system).error);
  QCOMPARE(readAll(launcher),changed);
  // The exact one of the AppImage before this version is brought up to date (#2939).
  const auto earlier=FileManagerIntegration::earlierLauncherForTesting(c);write(launcher,earlier,programMode);
  QVERIFY(!FileManagerIntegration::apply(system).error);QVERIFY(readAll(launcher)!=earlier);
 }
 // #2132 R2-2: even when the AppImage's record still names the package's DING script (its update
 // failed), the AppImage's removal and passes never delete what the package wrote.
 void theAppImageNeverRemovesThePackagesScripts() {
  Fixture f;auto& c=f.context;c.installation="appimage";f.installDing();
  const SearchPath tools(c.searchPath);
  QVERIFY(!FileManagerIntegration::apply(c).error);
  const auto recordFile=QDir(c.dataRoot).filePath("file-manager/appimage.owned");const auto before=readAll(recordFile);
  auto system=c;system.installation="system";QVERIFY(!FileManagerIntegration::apply(system).error);
  write(recordFile,before);
  QVERIFY(QFile::remove(c.appImage));
  QVERIFY(!FileManagerIntegration::cleanupIfMissing(c));
  for(const auto& name:{script,encryptedScript})QVERIFY(readAll(f.ding(name)).contains("launcher='"+c.systemLauncher.toUtf8()+"'\n"));
 }
 // DING's scripts are the package's own: one reached through another name for the same folder isn't moved (#2119).
 void cosmicMergeLeavesOtherEntriesUnchanged() {
  Fixture f;auto& c=f.context;c.installation="appimage";f.installCosmic();
  const QByteArray layouts[]={
   "[\n    (name: \"Open\", confirm: false, selection: Any, steps: [\"xdg-open %F\"]),\n]\n",
   "// mine\n[ContextActionPreset(name:r#\"Say \"hi\"\"#,selection:folders,steps:[\"echo \\\"\\u{e9}\\\" %F\",],),/* note */ (confirm:true)]",
   "[]",
   "",
  };
  for(const auto& original:layouts) {
   write(f.cosmic(),original);QFile::remove(f.cosmic()+".putgd-backup");
   auto on=c;on.enabled=true;
   auto result=FileManagerIntegration::apply(on);
   QVERIFY2(!result.error,qPrintable(result.error.message+" "+original));
   const auto text=readAll(f.cosmic());
   QCOMPARE(text.count("Upload with put.gd"),1);QCOMPARE(text.count("Upload encrypted with put.gd"),1);
   if(original.contains("Open"))QVERIFY(text.startsWith(original.left(original.size()-2)));
   if(original.contains("Say"))QVERIFY(text.contains("[ContextActionPreset(name:r#\"Say \"hi\"\"#,selection:folders,steps:[\"echo \\\"\\u{e9}\\\" %F\",],),/* note */ (confirm:true),\n"));
   QCOMPARE(readAll(f.cosmic()+".putgd-backup"),original);
   // Applying again changes nothing.
   QVERIFY(!FileManagerIntegration::apply(on).written.contains(f.cosmic()));
   auto off=c;off.enabled=false;
   result=FileManagerIntegration::apply(off);
   QVERIFY2(!result.error,qPrintable(result.error.message));
   const auto after=readAll(f.cosmic());
   QVERIFY(!after.contains("Upload with put.gd"));QVERIFY(!after.contains("Upload encrypted with put.gd"));
   // A pretty list round-trips byte for byte; put.gd's line leaves its own break in a compact one.
   if(original.contains("Open"))QCOMPARE(after,original);
   if(original=="[]")QCOMPARE(after,QByteArray("[\n]"));
   if(original.isEmpty())QCOMPARE(after,QByteArray("[\n]\n"));
   if(original.contains("Say"))QVERIFY(after.startsWith("// mine\n[ContextActionPreset(name:r#\"Say \"hi\"\"#,selection:folders,steps:[\"echo \\\"\\u{e9}\\\" %F\",],),/* note */ (confirm:true),"));
  }
 }
 void unparseableCosmicValueIsLeftAlone() {
  Fixture f;auto& c=f.context;c.installation="appimage";f.installCosmic();
  for(const auto& broken:{QByteArray("[(name: \"x\", bogus: 1)]"),QByteArray("[(name: \"x\""),QByteArray("#![enable(implicit_some)]\n[]"),
       QByteArray("[(selection: Some)]"),QByteArray("[(name: \"\\q\")]"),QByteArray("[\"\xff\"]")}) {
   write(f.cosmic(),broken);QFile::remove(f.cosmic()+".putgd-backup");
   const auto result=FileManagerIntegration::apply(c);
   QCOMPARE(result.error.code,QString("cosmic_context_actions_unparseable"));
   QCOMPARE(readAll(f.cosmic()),broken);QVERIFY(!QFileInfo::exists(f.cosmic()+".putgd-backup"));
   // Everything else is still written.
   QVERIFY(QFileInfo::exists(f.menu(menuFiles[0])));
  }
 }
 void deletedAppImageCleanupRemovesOwnedFilesOnly() {
  Fixture f;auto& c=f.context;c.installation="appimage";f.installCosmic();
  const SearchPath tools(c.searchPath);
  const auto unrelated=QByteArray("[\n    (name: \"Mine\", steps: [\"xdg-open %F\"]),\n]\n");
  write(f.cosmic(),unrelated);
  QVERIFY(!FileManagerIntegration::apply(c).error);
  QVERIFY(!FileManagerIntegration::cleanupIfMissing(c));
  QVERIFY(QFileInfo::exists(f.menu(menuFiles[0])));
  // An update wrote the next image under a new name: not missing.
  QVERIFY(QFile::remove(c.appImage));
  // The last two are a browser's numbered copies (#3015).
  for(const QString name:{"putgd-26.1101.1-x86_64.AppImage","putgd-26.1101.1-x86_64 (1).AppImage","putgd-26.1101.1-x86_64(1).AppImage"}) {
   write(f.path("Applications/"+name),elfImage(updateInformation),programMode);
   QVERIFY(!FileManagerIntegration::cleanupIfMissing(c));
   QVERIFY2(QFileInfo::exists(f.menu(menuFiles[0])),qPrintable(name));
   QVERIFY(QFile::remove(f.path("Applications/"+name)));
  }
  // Another channel's image is not this installation, nor is one under a name put.gd doesn't know.
  write(f.path("Applications/putgd-26.1101.3-x86_64 (old).AppImage"),elfImage(updateInformation),programMode);
  write(f.path("Applications/putgd-26.1101.2-x86_64.AppImage"),elfImage("zsync|https://app.put.gd/dl/stable/appimage.zsync"),programMode);
  write(f.menu("kio/servicemenus/other.desktop"),"[Desktop Entry]\n");
  const auto error=FileManagerIntegration::cleanupIfMissing(c);
  QVERIFY2(!error,qPrintable(error.message));
  for(const auto& relative:allMenuFiles)QVERIFY(!QFileInfo::exists(f.menu(relative)));
  for(const auto& name:{script,encryptedScript}){QVERIFY(!QFileInfo::exists(f.nautilus(name)));QVERIFY(!QFileInfo::exists(f.caja(name)));}
  QVERIFY(!QFileInfo::exists(FileManagerIntegration::launcherPath(c)));
  QVERIFY(!QFileInfo::exists(QDir(c.dataRoot).filePath("file-manager/appimage.owned")));
  QCOMPARE(readAll(f.cosmic()),unrelated);QVERIFY(QFileInfo::exists(f.menu("kio/servicemenus/other.desktop")));
 }
 // #2939: with the image go the commands in ~/.local/bin, the icon copy and put.gd's own notes, by the same watch.
 void deletedAppImageTakesItsCommandsAndNotes_data() {
  QTest::addColumn<QString>("change");QTest::addColumn<QStringList>("stay");
  const QString commands="home/.local/bin/putgd",cli="home/.local/bin/putgd-cli",icon="cache/putgd/putgd.svg";
  const QString own="put.gd's data/putgd/file-manager/",stamp=own+"appimage.stamp",encrypted=own+"encrypted-entry-hidden",images=own+"upload-images-only",record="put.gd's data/putgd/cli-path/appimage.owned";
  const QStringList all{commands,cli,icon,stamp,encrypted,images,record};
  QTest::newRow("deleted")<<QString()<<QStringList{};
  QTest::newRow("an edited command stays")<<"edited"<<QStringList{commands};
  QTest::newRow("a link of the user's stays")<<"link"<<QStringList{commands};
  QTest::newRow("a pipe of the user's stays")<<"pipe"<<QStringList{commands};
  QTest::newRow("commands of another image stay")<<"other image"<<QStringList{commands,cli,record};
  QTest::newRow("in the default cache folder")<<"default cache"<<QStringList{};
  QTest::newRow("another file as icon stays")<<"icon"<<QStringList{icon};
  QTest::newRow("a package reads the markers too")<<"package"<<QStringList{encrypted,images};
  QTest::newRow("updated in place")<<"updated"<<all;
  QTest::newRow("on a drive that isn't mounted")<<"folder"<<all;
 }
 void deletedAppImageTakesItsCommandsAndNotes() {
  QFETCH(QString,change);QFETCH(QStringList,stay);
  Fixture f;auto& c=f.context;c.installation="appimage";const SearchPath tools(c.searchPath);
  write(f.path("bin/sleep"),"#!/bin/sh\n",programMode);  // the grace for updates
  // An image reached through a link, as /home is on some systems, and with a quote in its name.
  const auto folder=f.path("Applications"),image=folder+"/put.gd's.AppImage";
  QVERIFY(QFile::rename(c.appImage,image));QVERIFY(QFile::link(folder,f.path("linked")));c.appImage=f.path("linked/put.gd's.AppImage");
  const auto commands=[&](const QString& appImage) {
   CommandLineToolsContext cli;cli.home=c.home;cli.dataHome=c.dataHome;cli.configHome=c.configHome;cli.dataRoot=c.dataRoot;cli.installation="appimage";
   cli.appImage=appImage;cli.pathEnvSet=true;cli.systemBinDirs={f.path("system bin")};return CommandLineTools::apply(cli).state;
  };
  QVERIFY(!FileManagerIntegration::apply(c).error);QCOMPARE(commands(c.appImage),QString("active"));
  QVERIFY(!FileManagerIntegration::setEncryptedEntryHidden(c.dataRoot,true,"catbox"));QVERIFY(!FileManagerIntegration::setImagesOnly(c.dataRoot,{"png"}));
  const QString cache=change=="default cache"?"home/.cache":"cache";const auto icon=f.path(cache+"/putgd/putgd.svg");write(icon,readAll(c.iconSource));
  const QStringList users{f.path("xdg config/putgd/config.json"),f.path("put.gd's data/putgd/history.sqlite3"),f.path("put.gd's data/putgd/captures/a.png"),f.path("cache/putgd/other")};
  for(const auto& path:users)write(path,"mine\n");
  const auto command=f.path("home/.local/bin/putgd");
  if(change=="edited")write(command,readAll(command)+"# mine\n",programMode);
  if(change=="link"){QVERIFY(QFile::rename(command,f.path("tool")));QVERIFY(QFile::link(f.path("tool"),command));}
  if(change=="pipe"){QVERIFY(QFile::remove(command));QCOMPARE(::mkfifo(QFile::encodeName(command).constData(),0600),0);}
  if(change=="other image"){write(f.path("elsewhere/putgd.AppImage"),elfImage(updateInformation),programMode);QCOMPARE(commands(f.path("elsewhere/putgd.AppImage")),QString("active"));}
  if(change=="icon")write(icon,"<svg>mine</svg>\n");
  if(change=="package")write(f.path("put.gd's data/putgd/file-manager/system.stamp"),"26.1031.1\n");
  if(change!="updated")QVERIFY(QFile::remove(image));if(change=="folder")QVERIFY(QDir(folder).removeRecursively());
  QCOMPARE(f.run(FileManagerIntegration::launcherPath(c),{"--cleanup-if-missing"},{},{{"HOME",c.home},{"XDG_CACHE_HOME",change=="default cache"?QString():f.path(cache)}}),0);
  QStringList left;
  for(const QString relative:{QString("home/.local/bin/putgd"),QString("home/.local/bin/putgd-cli"),cache+"/putgd/putgd.svg",QString("put.gd's data/putgd/file-manager/appimage.stamp"),
      QString("put.gd's data/putgd/file-manager/encrypted-entry-hidden"),QString("put.gd's data/putgd/file-manager/upload-images-only"),QString("put.gd's data/putgd/cli-path/appimage.owned")})if(QFileInfo::exists(f.path(relative)))left<<relative;
  QCOMPARE(left,stay);
  for(const auto& path:users)QCOMPARE(readAll(path),QByteArray("mine\n"));
 }
 // #3014: deleted and put back while put.gd runs: the removal watch has taken everything, and the resident writes it again.
 void appImagePutBackGetsItsCommandsAndEntriesAgain() {
  Fixture f;auto& c=f.context;c.installation="appimage";const SearchPath tools(c.searchPath);
  write(f.path("bin/sleep"),"#!/bin/sh\n",programMode);
  const auto put=[&] {
   CommandLineToolsContext cli;cli.home=c.home;cli.dataHome=c.dataHome;cli.configHome=c.configHome;cli.dataRoot=c.dataRoot;cli.installation="appimage";
   cli.appImage=c.appImage;cli.pathEnvSet=true;cli.systemBinDirs={f.path("system bin")};
   return !FileManagerIntegration::apply(c).error&&CommandLineTools::apply(cli).state=="active";
  };
  QVERIFY(put());
  const auto command=f.path("home/.local/bin/putgd"),entry=f.menu("nemo/actions/putgd-upload.nemo_action"),launcher=FileManagerIntegration::launcherPath(c);
  QVERIFY(QFileInfo::exists(command)&&QFileInfo::exists(entry));
  const auto image=readAll(c.appImage);int returned=0;
  AppImageWatch watch(c.appImage,200);
  connect(&watch,&AppImageWatch::returned,this,[&]{++returned;QVERIFY(put());});
  // Another download in the same folder.
  write(QFileInfo(c.appImage).dir().filePath("other.AppImage"),"other",programMode);
  PUTGD_COMPARE_STEADY(returned,0,700);
  // Downloaded again: nothing happens until it is made executable.
  QVERIFY(QFile::remove(c.appImage));QCOMPARE(f.run(launcher,{"--cleanup-if-missing"}),0);
  QVERIFY(!QFileInfo::exists(command)&&!QFileInfo::exists(entry));
  write(c.appImage,image);
  PUTGD_COMPARE_STEADY(returned,0,700);
  QVERIFY(QFile::setPermissions(c.appImage,programMode));
  PUTGD_TRY_COMPARE(returned,1);QVERIFY(QFileInfo::exists(command)&&QFileInfo::exists(entry));
  // Moved away and back, as from the trash: the same file with the same dates.
  QVERIFY(QFile::rename(c.appImage,f.path("trash")));QCOMPARE(f.run(launcher,{"--cleanup-if-missing"}),0);QVERIFY(!QFileInfo::exists(command));
  QVERIFY(QFile::rename(f.path("trash"),c.appImage));
  PUTGD_COMPARE_STEADY(returned,2,700);QVERIFY(QFileInfo::exists(command)&&QFileInfo::exists(entry));
 }
 // #2337: Gear Lever's Reload metadata trashes a custom-named AppImage and installs put.gd.appimage
 // (or a numbered/versioned put.gd*.appimage). Cleanup preserves menu entries only for matching put.gd names.
 // An older AppImage wrote one COSMIC entry: the next start replaces it with both, in order,
 // and the launcher's shell cleanup later removes both lines (#2119).
 // A user manager at this runtime directory; nothing answers the socket (#1112).
 static void managerSocket(const QString& runtime) {
  QVERIFY(QDir().mkpath(runtime+"/systemd"));
  const int fd=::socket(AF_UNIX,SOCK_STREAM,0);QVERIFY(fd>=0);
  sockaddr_un address{};address.sun_family=AF_UNIX;const auto bytes=QFile::encodeName(runtime+"/systemd/private");
  QVERIFY(size_t(bytes.size())<sizeof(address.sun_path));std::memcpy(address.sun_path,bytes.constData(),size_t(bytes.size()));
  QCOMPARE(::bind(fd,reinterpret_cast<const sockaddr*>(&address),sizeof(address)),0);::close(fd);
 }
 // "Other uploads go to": the image host's marker lists the types Upload with put.gd takes, at the path the
 // plugins read, and the one matcher the Nautilus, Caja and Peony plugins share reads names and URIs by it.
 // #2136: the resident's marker hides Upload encrypted with put.gd. The Nemo and PCManFM-Qt
 // conditions in the per-user copies (the packaged files' text) find it the way those file
 // managers run them, through /bin/sh, under $XDG_DATA_HOME or else ~/.local/share.
 void folioForeignHelperConflictSkipsBothAndLeavesDirPermissionsUntouched() {
  Fixture f;auto& c=f.context;c.installation="appimage";
  const auto manifestPath=f.menu("folio/plugins/putgd/manifest.json");
  const auto uploadPath=f.menu("folio/plugins/putgd/upload");
  const auto pluginDir=QFileInfo(manifestPath).path();
  write(uploadPath,"#!/bin/sh\necho foreign\n",programMode);
  QCOMPARE(::chmod(QFile::encodeName(pluginDir).constData(),0775),0);
  const auto result=FileManagerIntegration::apply(c);
  QVERIFY2(!result.error,qPrintable(result.error.message));
  QVERIFY(result.skipped.contains(manifestPath));QVERIFY(result.skipped.contains(uploadPath));
  QVERIFY(!QFileInfo::exists(manifestPath));
  QCOMPARE(readAll(uploadPath),QByteArray("#!/bin/sh\necho foreign\n"));
  struct stat st{};
  QCOMPARE(::lstat(QFile::encodeName(pluginDir).constData(),&st),0);
  QCOMPARE(st.st_mode&07777,mode_t(0775));
 }
 void folioHelperMissingLauncherUsesHashVerifiedCleanup() {
  Fixture f;auto& c=f.context;c.installation="appimage";
  const auto manifestPath=f.menu("folio/plugins/putgd/manifest.json");
  const auto uploadPath=f.menu("folio/plugins/putgd/upload");
  const auto pluginDir=QFileInfo(manifestPath).path();
  const auto result=FileManagerIntegration::apply(c);
  QVERIFY2(!result.error,qPrintable(result.error.message));
  // Unmodified helper + manifest: missing launcher removes both and prunes the empty folder.
  QVERIFY(QFile::remove(result.launcher));
  QCOMPARE(f.run(uploadPath,{"--upload","--","/a"},pluginDir),0);
  QVERIFY(!QFileInfo::exists(manifestPath));QVERIFY(!QFileInfo::exists(uploadPath));
  QVERIFY(!QFileInfo::exists(pluginDir));
  // Edited helper (still marked): missing launcher leaves both edited helper and manifest untouched.
  QVERIFY(!FileManagerIntegration::apply(c).error);
  const auto edited=readAll(uploadPath)+"# custom\n";
  write(uploadPath,edited,programMode);
  QVERIFY(QFile::remove(result.launcher));
  QCOMPARE(f.run(uploadPath,{"--upload","--","/a"},pluginDir),0);
  QCOMPARE(readAll(uploadPath),edited);QVERIFY(QFileInfo::exists(manifestPath));
 }
 void folioPartialMoveAsideRollsBackAndFifoDoesNotBlock() {
  Fixture f;auto& c=f.context;c.installation="appimage";
  const auto manifestPath=f.menu("folio/plugins/putgd/manifest.json");
  const auto uploadPath=f.menu("folio/plugins/putgd/upload");
  QVERIFY(!FileManagerIntegration::apply(c).error);
  const auto origManifest=readAll(manifestPath),origUpload=readAll(uploadPath);
  const auto packagedManifest=FileManagerIntegration::packagedMenu("folio/plugins/putgd/manifest.json");
  write(QDir(c.dataDirs[0]).filePath("folio/plugins/putgd/manifest.json"),packagedManifest);
  // Pre-populate the backup target for upload so moving the second file fails; manifest must roll back.
  write(QDir(c.stateRoot).filePath("file-manager-replaced/folio-partial/data/folio/plugins/putgd/upload"),"occupied\n");
  c.installation="system";c.replacedStamp="folio-partial";
  auto sysResult=FileManagerIntegration::apply(c);
  QCOMPARE(sysResult.error.code,QString("file_manager_io"));
  QVERIFY(!sysResult.removed.contains(manifestPath));QVERIFY(!sysResult.removed.contains(uploadPath));
  QCOMPARE(readAll(manifestPath),origManifest);QCOMPARE(readAll(uploadPath),origUpload);
  QVERIFY(!QFileInfo::exists(QDir(c.stateRoot).filePath("file-manager-replaced/folio-partial/data/folio/plugins/putgd/manifest.json")));
  // A FIFO at upload must be rejected by lstat before any open/read.
  QVERIFY(QFile::remove(uploadPath));
  QCOMPARE(::mkfifo(QFile::encodeName(uploadPath).constData(),0600),0);
  c.replacedStamp="folio-fifo";
  sysResult=FileManagerIntegration::apply(c);
  QVERIFY2(!sysResult.error,qPrintable(sysResult.error.message));
  QCOMPARE(readAll(manifestPath),origManifest);
  QVERIFY(QFile::remove(uploadPath));
 }
};
QTEST_GUILESS_MAIN(FileManagerIntegrationTest)
#include "test_file_manager_integration.moc"
