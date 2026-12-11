#include "app/CommandLineTools.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>
#include <sys/stat.h>

using namespace putgd;

namespace {
QString makeExecutable(const QString& path, const QByteArray& content = QByteArrayLiteral("#!/bin/sh\nexit 0\n")) {
 QDir().mkpath(QFileInfo(path).path());
 QFile file(path);
 if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
 file.write(content);
 file.close();
 file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                     QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther);
 return path;
}

QByteArray readAll(const QString& path) {
 QFile file(path);
 return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
} // namespace

class CommandLineToolsTest final : public QObject {
 Q_OBJECT
private slots:
 void nonManagedAndEditedFilesAreRefused() {
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const auto home = temp.filePath("home");
  const auto binDir = home + "/.local/bin";
  const auto dataRoot = home + "/.local/share/putgd";
  const auto appImage = makeExecutable(home + "/Applications/putgd-v1.AppImage");
  QVERIFY(!appImage.isEmpty());

  // Pre-existing user-owned putgd-cli script (not managed) must never be overwritten.
  const QByteArray userScript = "#!/bin/sh\necho custom-user-cli\n";
  const auto userCli = makeExecutable(binDir + "/putgd-cli", userScript);
  QVERIFY(!userCli.isEmpty());

  CommandLineToolsContext ctx;
  ctx.home = home;
  ctx.dataRoot = dataRoot;
  ctx.installation = QStringLiteral("appimage");
  ctx.appImage = appImage;
  ctx.pathEnv = binDir + ":/usr/bin";
  ctx.pathEnvSet = true;
  ctx.systemBinDirs = {temp.filePath("sysbin")};

  auto res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("conflict"));
  QCOMPARE(res.conflictNames, QStringList{QStringLiteral("putgd-cli")});
  QCOMPARE(readAll(userCli), userScript);
  QCOMPARE(res.managed.size(), 1);
  QVERIFY(QFileInfo::exists(binDir + "/putgd"));

  // User edits put.gd's managed putgd shim while keeping the managed marker intact:
  // must be refused on AppImage move/refresh AND preserved on toggle-off.
  const auto editedShim = readAll(binDir + "/putgd") + "# user customization\n";
  {
   QFile f(binDir + "/putgd");
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   QCOMPARE(f.write(editedShim), editedShim.size());
  }

  const auto movedImage = makeExecutable(home + "/Applications/putgd-v2.AppImage");
  ctx.appImage = movedImage;
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("conflict"));
  QCOMPARE(res.conflictNames, (QStringList{QStringLiteral("putgd"), QStringLiteral("putgd-cli")}));
  QCOMPARE(readAll(binDir + "/putgd"), editedShim);
  QCOMPARE(readAll(userCli), userScript);

  // Symlink at a shim path must also be refused and left untouched.
  QVERIFY(QFile::remove(userCli));
  const auto symlinkTarget = makeExecutable(temp.filePath("elsewhere/tool"));
  QVERIFY(QFile::link(symlinkTarget, userCli));
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("conflict"));
  QVERIFY(QFileInfo(userCli).isSymLink());
  QCOMPARE(QFileInfo(userCli).symLinkTarget(), symlinkTarget);

  // FIFO at a shim path must be rejected immediately without blocking and left untouched.
  QVERIFY(QFile::remove(userCli));
  QCOMPARE(::mkfifo(QFile::encodeName(userCli).constData(), 0600), 0);
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("conflict"));
  struct stat fifoStat{};
  QCOMPARE(::lstat(QFile::encodeName(userCli).constData(), &fifoStat), 0);
  QVERIFY(S_ISFIFO(fifoStat.st_mode));

  // FIFO at the ownership-record path must also never block readRecord or writeFileAtomic.
  QVERIFY(QFile::remove(userCli));
  const auto record = CommandLineTools::recordPath(dataRoot);
  QVERIFY(QDir().mkpath(QFileInfo(record).path()));
  QFile::remove(record);
  QCOMPARE(::mkfifo(QFile::encodeName(record).constData(), 0600), 0);
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("error"));
  QCOMPARE(::lstat(QFile::encodeName(record).constData(), &fifoStat), 0);
  QVERIFY(S_ISFIFO(fifoStat.st_mode));
 }

 void nativeInstallBacksOffAndRetiresManagedShims() {
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const auto home = temp.filePath("home");
  const auto binDir = home + "/.local/bin";
  const auto dataRoot = home + "/.local/share/putgd";
  const auto sysBin = temp.filePath("sysbin");
  const auto appImage = makeExecutable(home + "/Applications/putgd.AppImage");

  CommandLineToolsContext ctx;
  ctx.home = home;
  ctx.dataRoot = dataRoot;
  ctx.installation = QStringLiteral("appimage");
  ctx.appImage = appImage;
  ctx.pathEnv = binDir + ":" + sysBin;
  ctx.pathEnvSet = true;
  ctx.systemBinDirs = {sysBin};

  // Initial AppImage run creates both shims.
  auto res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("active"));
  QVERIFY(QFileInfo::exists(binDir + "/putgd"));
  QVERIFY(QFileInfo::exists(binDir + "/putgd-cli"));

  // Native /usr/bin/putgd appears: must back off and retire untouched AppImage shims
  // so ~/.local/bin never shadows the native package.
  const auto nativePutgd = makeExecutable(sysBin + "/putgd");
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("native_installed"));
  QCOMPARE(res.nativePaths, QStringList{nativePutgd});
  QVERIFY(!QFileInfo::exists(binDir + "/putgd"));
  QVERIFY(!QFileInfo::exists(binDir + "/putgd-cli"));

  // Native binary removed, only native putgd-cli present: still backs off.
  QVERIFY(QFile::remove(nativePutgd));
  const auto nativeCli = makeExecutable(sysBin + "/putgd-cli");
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("native_installed"));
  QCOMPARE(res.nativePaths, QStringList{nativeCli});
  QVERIFY(!QFileInfo::exists(binDir + "/putgd"));
  QVERIFY(!QFileInfo::exists(binDir + "/putgd-cli"));

  // Native install completely removed: AppImage creates shims again.
  QVERIFY(QFile::remove(nativeCli));
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("active"));
  QVERIFY(QFileInfo::exists(binDir + "/putgd"));
  QVERIFY(QFileInfo::exists(binDir + "/putgd-cli"));
 }

 void toggleOffRemovesOnlyManagedShims() {
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const auto home = temp.filePath("home");
  const auto binDir = home + "/.local/bin";
  const auto dataRoot = home + "/.local/share/putgd";
  const auto appImage = makeExecutable(home + "/Applications/putgd.AppImage");

  CommandLineToolsContext ctx;
  ctx.home = home;
  ctx.dataRoot = dataRoot;
  ctx.installation = QStringLiteral("appimage");
  ctx.appImage = appImage;
  ctx.pathEnv = binDir + ":/usr/bin";
  ctx.pathEnvSet = true;
  ctx.systemBinDirs = {temp.filePath("sysbin")};

  auto res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("active"));

  // Edit putgd-cli so it is no longer untouched; leave putgd untouched.
  const auto editedCli = readAll(binDir + "/putgd-cli") + "# keep me\n";
  {
   QFile f(binDir + "/putgd-cli");
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   QCOMPARE(f.write(editedCli), editedCli.size());
  }

  ctx.enabled = false;
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("disabled"));
  QVERIFY(!QFileInfo::exists(binDir + "/putgd"));
  QVERIFY(QFileInfo::exists(binDir + "/putgd-cli"));
  QCOMPARE(readAll(binDir + "/putgd-cli"), editedCli);
  QCOMPARE(res.preservedNames, QStringList{QStringLiteral("putgd-cli")});
  QVERIFY(!QFileInfo::exists(CommandLineTools::recordPath(dataRoot)));
 }

 void replacementSymlinkTargetSurvivesDisableAndNativeBackOff() {
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const auto home = temp.filePath("home");
  const auto binDir = home + "/.local/bin";
  const auto dataRoot = home + "/.local/share/putgd";
  const auto sysBin = temp.filePath("sysbin");
  const auto appImage = makeExecutable(home + "/Applications/putgd.AppImage");

  CommandLineToolsContext ctx;
  ctx.home = home;
  ctx.dataRoot = dataRoot;
  ctx.installation = QStringLiteral("appimage");
  ctx.appImage = appImage;
  ctx.pathEnv = binDir + ":" + sysBin;
  ctx.pathEnvSet = true;
  ctx.systemBinDirs = {sysBin};

  // Case 1: disable after moving putgd-cli elsewhere and symlinking the shim path to it.
  auto res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("active"));
  const auto movedCli = temp.filePath("moved/putgd-cli-copy");
  QVERIFY(QDir().mkpath(QFileInfo(movedCli).path()));
  QVERIFY(QFile::rename(binDir + "/putgd-cli", movedCli));
  QVERIFY(QFile::link(movedCli, binDir + "/putgd-cli"));

  ctx.enabled = false;
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("disabled"));
  QVERIFY(!QFileInfo::exists(binDir + "/putgd"));
  QVERIFY(QFileInfo(binDir + "/putgd-cli").isSymLink());
  QCOMPARE(QFileInfo(binDir + "/putgd-cli").symLinkTarget(), movedCli);
  QVERIFY(QFileInfo::exists(movedCli));
  QCOMPARE(res.preservedNames, QStringList{QStringLiteral("putgd-cli")});

  // Case 2: native install back-off after moving putgd-cli elsewhere and symlinking it.
  QVERIFY(QFile::remove(binDir + "/putgd-cli"));
  QVERIFY(QFile::remove(movedCli));
  ctx.enabled = true;
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("active"));
  QVERIFY(QFile::rename(binDir + "/putgd-cli", movedCli));
  QVERIFY(QFile::link(movedCli, binDir + "/putgd-cli"));

  const auto nativePutgd = makeExecutable(sysBin + "/putgd");
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("native_installed"));
  QCOMPARE(res.nativePaths, QStringList{nativePutgd});
  QVERIFY(!QFileInfo::exists(binDir + "/putgd"));
  QVERIFY(QFileInfo(binDir + "/putgd-cli").isSymLink());
  QCOMPARE(QFileInfo(binDir + "/putgd-cli").symLinkTarget(), movedCli);
  QVERIFY(QFileInfo::exists(movedCli));
  QCOMPARE(res.preservedNames, QStringList{QStringLiteral("putgd-cli")});
 }

 void homeVarHomeCanonicalizationRefreshPathAndIsolation() {
  QTemporaryDir temp;
  QVERIFY(temp.isValid());
  const auto realHomeRoot = temp.filePath("var/home");
  const auto realHome = realHomeRoot + "/alice";
  QVERIFY(QDir().mkpath(realHome));
  const auto aliasHomeRoot = temp.filePath("home");
  QVERIFY(QFile::link(realHomeRoot, aliasHomeRoot));
  const auto aliasHome = aliasHomeRoot + "/alice";

  // /home/alice vs /var/home/alice XDG defaults must NOT look isolated.
  QVERIFY(!CommandLineTools::isIsolatedSession(aliasHome, realHome + "/.config", realHome + "/.local/share"));
  QVERIFY(!CommandLineTools::isIsolatedSession(realHome, aliasHome + "/.config", aliasHome + "/.local/share"));
  QVERIFY(!CommandLineTools::isIsolatedSession(realHome, {}, {}));
  // Custom XDG dir MUST be detected as isolated.
  QVERIFY(CommandLineTools::isIsolatedSession(realHome, temp.filePath("custom-cfg"), {}));
  QVERIFY(CommandLineTools::isIsolatedSession(realHome, {}, temp.filePath("custom-data")));

  // PATH detection must agree across /home and /var/home even before ~/.local/bin exists.
  QVERIFY(CommandLineTools::isDirectoryInPath(aliasHome + "/.local/bin", realHome + "/.local/bin:/usr/bin"));
  QVERIFY(CommandLineTools::isDirectoryInPath(realHome + "/.local/bin", aliasHome + "/.local/bin:/usr/bin"));
  QVERIFY(!CommandLineTools::isDirectoryInPath(realHome + "/.local/bin", "/usr/local/bin:/usr/bin"));

  const auto appV1Alias = makeExecutable(aliasHome + "/Applications/putgd-26.1210.AppImage");
  const auto appV2Real = makeExecutable(realHome + "/Applications/put.gd.appimage");
  const auto dataRoot = realHome + "/.local/share/putgd";

  // Create via /home/alice spelling with PATH using /var/home/alice spelling.
  CommandLineToolsContext ctx;
  ctx.home = aliasHome;
  ctx.dataRoot = dataRoot;
  ctx.installation = QStringLiteral("appimage");
  ctx.appImage = appV1Alias;
  ctx.pathEnv = realHome + "/.local/bin:/usr/bin";
  ctx.pathEnvSet = true;
  ctx.systemBinDirs = {temp.filePath("sysbin")};

  auto res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("active"));
  QVERIFY(res.inPath);
  const auto canonicalV1 = CommandLineTools::canonicalPath(appV1Alias);
  QVERIFY(canonicalV1.contains(QStringLiteral("/var/home/alice/")));
  QVERIFY(readAll(realHome + "/.local/bin/putgd").contains(canonicalV1.toUtf8()));
  QVERIFY(readAll(realHome + "/.local/bin/putgd-cli").contains("--cli \"$@\""));

  // Isolated session must skip without touching ~/.local/bin.
  auto isolatedCtx = ctx;
  isolatedCtx.isolated = true;
  isolatedCtx.allowIsolated = false;
  isolatedCtx.enabled = false;
  res = CommandLineTools::apply(isolatedCtx);
  QCOMPARE(res.state, QStringLiteral("skipped_isolated"));
  QVERIFY(QFileInfo::exists(realHome + "/.local/bin/putgd"));
  QVERIFY(QFileInfo::exists(realHome + "/.local/bin/putgd-cli"));

  // Refresh after Gear Lever / manual move using /var/home spelling and PATH without ~/.local/bin.
  ctx.home = realHome;
  ctx.appImage = appV2Real;
  ctx.pathEnv = QStringLiteral("/usr/local/bin:/usr/bin");
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("active"));
  QVERIFY(!res.inPath);
  const auto canonicalV2 = CommandLineTools::canonicalPath(appV2Real);
  QVERIFY(readAll(aliasHome + "/.local/bin/putgd").contains(canonicalV2.toUtf8()));
  QVERIFY(readAll(aliasHome + "/.local/bin/putgd-cli").contains(canonicalV2.toUtf8()));

  // Toggle off via /home spelling cleanly removes shims created/refreshed under /var/home.
  ctx.home = aliasHome;
  ctx.enabled = false;
  res = CommandLineTools::apply(ctx);
  QCOMPARE(res.state, QStringLiteral("disabled"));
  QVERIFY(!QFileInfo::exists(realHome + "/.local/bin/putgd"));
  QVERIFY(!QFileInfo::exists(realHome + "/.local/bin/putgd-cli"));
 }
};

QTEST_GUILESS_MAIN(CommandLineToolsTest)
#include "test_command_line_tools.moc"
