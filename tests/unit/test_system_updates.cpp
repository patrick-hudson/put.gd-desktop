#include "core/SystemUpdates.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>
using namespace putgd;
// Which DEB/RPM installs update from put.gd's own repository (#293 phase 2),
// read from the repository file the package adds, and which updater opens.
class SystemUpdatesTest:public QObject {
 Q_OBJECT
 QTemporaryDir root;
 const QString repository="https://pkg.put.gd";
 void write(const QString& path,const QByteArray& text){
  QDir().mkpath(QFileInfo(root.filePath(path.mid(1))).path());QFile file(root.filePath(path.mid(1)));QVERIFY(file.open(QIODevice::WriteOnly));file.write(text);
 }
 QJsonObject action(const QString& target,update::UpdaterChoice choice={}) {return update::systemAction(target,root.path(),repository,choice);}
 static QByteArray sources(const QByteArray& extra={},const QByteArray& uri="https://pkg.put.gd/apt/ubuntu24.04"){
  return "# put.gd nightly packages\nTypes: deb\nURIs: "+uri+"\nSuites: nightly\nComponents: main\nArchitectures: amd64\n"+extra+
   "Signed-By:\n -----BEGIN PGP PUBLIC KEY BLOCK-----\n .\n mQINBGc=\n -----END PGP PUBLIC KEY BLOCK-----\n";
 }
private slots:
 void init(){QVERIFY(root.isValid());QDir(root.path()+"/etc").removeRecursively();QDir(root.path()+"/share").removeRecursively();}
 void aptSourceInUseMakesTheSystemUpdaterOwnUpdates(){
  write("/etc/apt/sources.list.d/putgd.sources",sources());
  const auto result=action("ubuntu24.04",{true,{"mintupdate","Update Manager","/usr/bin/mintupdate",{}}});
  QCOMPARE(result["kind"].toString(),QString("software-updates"));QCOMPARE(result["manager"].toString(),QString("apt"));
  QCOMPARE(result["channel"].toString(),QString("nightly"));QCOMPARE(result["command"].toString(),QString("sudo apt update && sudo apt upgrade"));
  QCOMPARE(result["updater"].toObject()["id"].toString(),QString("mintupdate"));
  // Without any updater the command is still offered.
  QVERIFY(action("ubuntu24.04")["updater"].isNull());
 }
 void disabledDeletedOrForeignSourcesFallBackToDownload(){
  QCOMPARE(action("debian13")["repository"].toString(),QString("absent"));
  write("/etc/apt/sources.list.d/putgd.sources",sources("Enabled: no\n","https://pkg.put.gd/apt/debian13"));
  QCOMPARE(action("debian13")["kind"].toString(),QString("download"));QCOMPARE(action("debian13")["repository"].toString(),QString("disabled"));
  // Another build label's archive, or another host, isn't this build's repository.
  write("/etc/apt/sources.list.d/putgd.sources",sources({},"https://pkg.put.gd/apt/ubuntu26.04"));
  QCOMPARE(action("debian13")["repository"].toString(),QString("other"));
  write("/etc/apt/sources.list.d/putgd.sources",sources({},"https://mirror.example/apt/debian13"));
  QCOMPARE(action("debian13")["repository"].toString(),QString("other"));
  // AppImage and development builds never have one.
  QCOMPARE(action("appimage")["repository"].toString(),QString("none"));
  QCOMPARE(action("")["repository"].toString(),QString("none"));
 }
 void archRepositoryChannelAndDowngradeCommands(){
  QCOMPARE(action("archlinux")["repository"].toString(),QString("absent"));
  write("/etc/pacman.d/putgd.conf","[putgd-nightly]\nSigLevel = PackageRequired DatabaseRequired\nServer = https://pkg.put.gd/pacman/x86_64/nightly\n");
  const auto result=action("archlinux");
  QCOMPARE(result["manager"].toString(),QString("pacman"));
  QCOMPARE(result["channel"].toString(),QString("nightly"));
  QCOMPARE(result["command"].toString(),QString("sudo pacman -Syu"));
  QCOMPARE(result["otherChannel"].toObject()["commands"].toArray().last().toString(),QString("sudo pacman -Syuu putgd"));
  write("/etc/pacman.d/putgd.conf","[putgd-nightly]\nServer = https://other.example/pacman/x86_64/nightly\n");
  QCOMPARE(action("archlinux")["repository"].toString(),QString("other"));
 }
 void dnfRepositoryFollowsItsEnabledFlag(){
  const QByteArray repo="[putgd-nightly]\nname=put.gd (nightly)\nbaseurl=https://pkg.put.gd/rpm/fedora/44/x86_64/nightly\nenabled=1\ngpgcheck=1\nrepo_gpgcheck=0\n";
  write("/etc/yum.repos.d/putgd.repo",repo);
  auto result=action("fedora44");QCOMPARE(result["kind"].toString(),QString("software-updates"));QCOMPARE(result["manager"].toString(),QString("dnf"));
  QCOMPARE(result["channel"].toString(),QString("nightly"));QCOMPARE(result["command"].toString(),QString("sudo dnf upgrade --refresh"));
  write("/etc/yum.repos.d/putgd.repo",QByteArray(repo).replace("enabled=1","enabled=0"));
  QCOMPARE(action("fedora44")["repository"].toString(),QString("disabled"));
  // The apt file means nothing to an RPM install.
  QFile::remove(root.filePath("etc/yum.repos.d/putgd.repo"));write("/etc/apt/sources.list.d/putgd.sources",sources());
  QCOMPARE(action("fedora44")["repository"].toString(),QString("absent"));
 }
 // Fedora 45 has its own RPM; the package's file names $releasever, and a file
 // written by an older Fedora 44 RPM names 44.
 void dnfRepositoryMatchesReleaseverOrTheBuildsOwnRelease(){
  const QByteArray repo="[putgd-stable]\nname=put.gd (stable)\nbaseurl=https://pkg.put.gd/rpm/fedora/$releasever/x86_64/stable\nenabled=1\ngpgcheck=1\n";
  write("/etc/yum.repos.d/putgd.repo",repo);
  for(const auto& target:{"fedora44","fedora45"}){
   const auto result=action(target);QCOMPARE(result["manager"].toString(),QString("dnf"));QCOMPARE(result["channel"].toString(),QString("stable"));
  }
  write("/etc/yum.repos.d/putgd.repo",QByteArray(repo).replace("$releasever","44"));
  QCOMPARE(action("fedora44")["channel"].toString(),QString("stable"));
  // Another release's fixed path is not this build's repository.
  QCOMPARE(action("fedora45")["repository"].toString(),QString("other"));
 }
 // #386: put.gd never changes the repository; it names the commands that move
 // to the other channel, which someone runs in a terminal.
 void repositoryInstallsExplainHowToMoveToTheOtherChannel(){
  write("/etc/apt/sources.list.d/putgd.sources",sources());
  auto other=action("ubuntu24.04")["otherChannel"].toObject();
  QCOMPARE(other["channel"].toString(),QString("stable"));
  QCOMPARE(other["commands"].toArray(),QJsonArray({"sudo install -m 644 /usr/share/putgd/repo/putgd-stable.sources /etc/apt/sources.list.d/putgd.sources",
   "sudo apt update","sudo apt install --allow-downgrades putgd/stable"}));
  QVERIFY(other["docs"].toString().endsWith("/putgd/put.gd-desktop/blob/main/docs/release/package-repositories.md#switching-channels"));
  QVERIFY(action("ubuntu24.04")["older"].isNull());
  write("/etc/apt/sources.list.d/putgd.sources",QByteArray(sources()).replace("Suites: nightly","Suites: stable"));
  QCOMPARE(action("ubuntu24.04")["channel"].toString(),QString("stable"));
  QCOMPARE(action("ubuntu24.04")["otherChannel"].toObject()["commands"].toArray().last().toString(),QString("sudo apt install --allow-downgrades putgd/nightly"));
  // A suite that's neither channel is someone's own setup: nothing to suggest.
  write("/etc/apt/sources.list.d/putgd.sources",QByteArray(sources()).replace("Suites: nightly","Suites: testing"));
  QCOMPARE(action("ubuntu24.04")["kind"].toString(),QString("software-updates"));QVERIFY(action("ubuntu24.04")["otherChannel"].isNull());
  write("/etc/yum.repos.d/putgd.repo","[putgd-stable]\nname=put.gd (stable)\nbaseurl=https://pkg.put.gd/rpm/fedora/44/x86_64/stable\nenabled=1\ngpgcheck=1\n");
  other=action("fedora44")["otherChannel"].toObject();QCOMPARE(other["channel"].toString(),QString("nightly"));
  QCOMPARE(other["commands"].toArray(),QJsonArray({"sudo install -m 644 /usr/share/putgd/repo/putgd-nightly.repo /etc/yum.repos.d/putgd.repo","sudo dnf distro-sync --refresh putgd"}));
  QCOMPARE(update::installFromRepositoryCommand("dnf","stable"),QString("sudo dnf distro-sync --refresh putgd"));
  // Disabled or absent: no repository channel, so nothing to move.
  QVERIFY(!action("debian13").contains("otherChannel"));
 }
 void theDesktopsOwnUpdaterComesFirst(){
  const auto all=[](const QString& program){return "/usr/bin/"+program;};
  QCOMPARE(update::softwareUpdater("X-Cinnamon",all).updater.id,QString("mintupdate"));
  QCOMPARE(update::softwareUpdater("KDE",all).updater.id,QString("plasma-discover"));
  QCOMPARE(update::softwareUpdater("KDE",all).updater.arguments,(QStringList{"--mode","update"}));
  QCOMPARE(update::softwareUpdater("ubuntu:GNOME",all).updater.id,QString("gnome-software"));
  // Plasma without Discover (d69) uses GNOME Software.
  const auto noDiscover=[](const QString& program){return program=="plasma-discover"?QString():"/usr/bin/"+program;};
  QCOMPARE(update::softwareUpdater("KDE",[](const QString& p){return p=="gnome-software"?QString("/usr/bin/gnome-software"):QString();}).updater.id,QString("gnome-software"));
  QCOMPARE(update::softwareUpdater("KDE",noDiscover).updater.program,QString("/usr/bin/mintupdate"));
  QVERIFY(!update::softwareUpdater("GNOME",[](const QString&){return QString();}).found);
  // Stock Ubuntu GNOME has only update-manager (Software Updater); when GNOME
  // Software, Update Manager or Discover is also installed, it still wins.
  const auto onlyUpdateManager=[](const QString& p){return p=="update-manager"?QString("/usr/bin/update-manager"):QString();};
  const auto ubuntu=update::softwareUpdater("ubuntu:GNOME",onlyUpdateManager);
  QVERIFY(ubuntu.found);QCOMPARE(ubuntu.updater.id,QString("update-manager"));QCOMPARE(ubuntu.updater.name,QString("Software Updater"));
  QCOMPARE(ubuntu.updater.program,QString("/usr/bin/update-manager"));QVERIFY(ubuntu.updater.arguments.isEmpty());
  const auto withUpdateManager=[](const QString& other){
   return [other](const QString& p){return p==other||p=="update-manager"?"/usr/bin/"+p:QString();};
  };
  QCOMPARE(update::softwareUpdater("ubuntu:GNOME",withUpdateManager("gnome-software")).updater.id,QString("gnome-software"));
  QCOMPARE(update::softwareUpdater("X-Cinnamon",withUpdateManager("mintupdate")).updater.id,QString("mintupdate"));
  QCOMPARE(update::softwareUpdater("KDE",withUpdateManager("plasma-discover")).updater.id,QString("plasma-discover"));
  // Only the known updaters are ever started.
  QVERIFY(!update::openSoftwareUpdates({{"kind","software-updates"},{"updater",QJsonObject{{"id","sh"},{"program","/bin/sh"}}}}));
  QVERIFY(!update::openSoftwareUpdates({{"kind","download"}}));
 }
};
QTEST_GUILESS_MAIN(SystemUpdatesTest)
#include "test_system_updates.moc"
