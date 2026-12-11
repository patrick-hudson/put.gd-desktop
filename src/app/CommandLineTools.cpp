#include "CommandLineTools.h"
#include "putgd/strings/resident.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QSaveFile>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>

namespace putgd {
namespace {
constexpr auto programMode = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                             QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther;
constexpr auto dataMode = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
constexpr auto modeBits = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                          QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
                          QFile::ReadOther | QFile::WriteOther | QFile::ExeOther;
constexpr qint64 maxManagedBytes = 64 * 1024;
const QByteArray managedMarker = QByteArrayLiteral("# X-putgd-Managed=true");

bool singleLine(const QString& value) { return !value.contains('\n') && !value.contains('\r'); }
QString shellQuoted(QString value) { return "'" + value.replace("'", "'\\''") + "'"; }
QString bytesHash(const QByteArray& bytes) { return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()); }

struct Identity {
 dev_t device = 0;
 ino_t inode = 0;
 off_t size = -1;
 timespec modified{};
 bool regular = false;
 bool mine = false;
 bool exists = false;
 bool same(const Identity& o) const {
  return regular && o.regular && mine && o.mine && device == o.device && inode == o.inode &&
         size == o.size && modified.tv_sec == o.modified.tv_sec && modified.tv_nsec == o.modified.tv_nsec;
 }
};

Identity inspectPath(const QString& path) {
 struct stat s{};
 Identity out;
 if (::lstat(QFile::encodeName(path).constData(), &s) != 0) return out;
 out.exists = true;
 out.regular = S_ISREG(s.st_mode);
 out.mine = s.st_uid == ::getuid();
 if (out.regular) {
  out.device = s.st_dev;
  out.inode = s.st_ino;
  out.size = s.st_size;
  out.modified = s.st_mtim;
 }
 return out;
}

QByteArray readSmallRegular(const QString& path, bool* ok = nullptr) {
 const auto id = inspectPath(path);
 if (!id.exists || !id.regular || !id.mine || id.size < 0 || id.size > maxManagedBytes) {
  if (ok) *ok = false;
  return {};
 }
 QFile file(path);
 const bool opened = file.open(QIODevice::ReadOnly);
 const auto bytes = opened ? file.read(maxManagedBytes + 1) : QByteArray{};
 const bool valid = opened && bytes.size() <= maxManagedBytes && id.same(inspectPath(path));
 if (ok) *ok = valid;
 return valid ? bytes : QByteArray{};
}

QByteArray shimBytes(const QString& name, const QString& canonicalTarget) {
 const auto missingMessage = putgd::strings::resident::command_line_tools::appimage_not_found(canonicalTarget);
 const auto execArgs = name == QLatin1String("putgd-cli")
                           ? QStringLiteral(" --cli \"$@\"")
                           : QStringLiteral(" \"$@\"");
 const QString script = QStringLiteral("#!/bin/sh\n") +
                        QString::fromLatin1(managedMarker) + QLatin1Char('\n') +
                        QStringLiteral("# X-putgd-CliShim=") + name + QLatin1Char('\n') +
                        QStringLiteral("target=") + shellQuoted(canonicalTarget) + QLatin1Char('\n') +
                        QStringLiteral("if [ ! -x \"$target\" ]; then\n") +
                        QStringLiteral("    printf '%s\\n' ") + shellQuoted(missingMessage) + QStringLiteral(" >&2\n") +
                        QStringLiteral("    exit 127\n") +
                        QStringLiteral("fi\n") +
                        QStringLiteral("exec \"$target\"") + execArgs + QLatin1Char('\n');
 return script.toUtf8();
}

bool hasShimMarkers(const QByteArray& bytes, const QString& name) {
 const auto lines = bytes.split('\n');
 return lines.contains(managedMarker) &&
        lines.contains(QByteArrayLiteral("# X-putgd-CliShim=") + name.toUtf8());
}

struct RecordedShim {
 QString name;
 QString hash;
 QString path;
};

struct Record {
 QString image;
 QHash<QString, RecordedShim> shims; // keyed by command name
};

Record readRecord(const QString& path) {
 Record record;
 bool ok = false;
 const auto bytes = readSmallRegular(path, &ok);
 if (!ok) return record;
 const auto lines = QString::fromUtf8(bytes).split('\n');
 if (!lines.contains(QString::fromLatin1(managedMarker))) return record;
 for (const auto& line : lines) {
  if (line.startsWith(QLatin1String("image "))) {
   record.image = line.mid(6);
  } else if (line.startsWith(QLatin1String("shim "))) {
   const auto rest = line.mid(5);
   const auto firstSpace = rest.indexOf(' ');
   if (firstSpace <= 0) continue;
   const auto name = rest.left(firstSpace);
   const auto afterName = rest.mid(firstSpace + 1);
   const auto secondSpace = afterName.indexOf(' ');
   if (secondSpace != 64) continue;
   const auto hash = afterName.left(64);
   const auto shimPath = afterName.mid(65);
   if (!CommandLineTools::commandNames().contains(name) || shimPath.isEmpty()) continue;
   record.shims.insert(name, {name, hash, shimPath});
  }
 }
 return record;
}

QByteArray recordBytes(const Record& record) {
 QString text = QString::fromLatin1(managedMarker) + QLatin1Char('\n');
 if (!record.image.isEmpty()) text += QStringLiteral("image ") + record.image + QLatin1Char('\n');
 for (const auto& name : CommandLineTools::commandNames()) {
  if (!record.shims.contains(name)) continue;
  const auto& shim = record.shims.value(name);
  text += QStringLiteral("shim ") + shim.name + QLatin1Char(' ') + shim.hash + QLatin1Char(' ') + shim.path + QLatin1Char('\n');
 }
 return text.toUtf8();
}

bool writeFileAtomic(const QString& path, const QByteArray& bytes, QFile::Permissions mode) {
 if (!QDir().mkpath(QFileInfo(path).path())) return false;
 QSaveFile file(path);
 file.setDirectWriteFallback(false);
 return file.open(QIODevice::WriteOnly) && file.setPermissions(mode) &&
        file.write(bytes) == bytes.size() && file.commit();
}

QStringList detectNativeInstalls(const CommandLineToolsContext& c, const QString& canonicalBinDir,
                                 const QString& canonicalHome, const QString& canonicalTarget,
                                 const QString& effectivePath) {
 QStringList searchDirs;
 if (!c.systemBinDirs.isEmpty()) {
  searchDirs = c.systemBinDirs;
 } else {
  searchDirs << QStringLiteral("/usr/bin") << QStringLiteral("/usr/local/bin");
  for (const auto& entry : effectivePath.split(':', Qt::SkipEmptyParts)) {
   if (!QDir::isAbsolutePath(entry)) continue;
   const auto canon = CommandLineTools::canonicalPath(entry);
   if (canon.isEmpty() || canon == canonicalBinDir) continue;
   if (!canonicalHome.isEmpty() && (canon == canonicalHome || canon.startsWith(canonicalHome + '/'))) continue;
   searchDirs << entry;
  }
 }
 QStringList found;
 QStringList seenCanonical;
 for (const auto& dir : std::as_const(searchDirs)) {
  if (!QDir::isAbsolutePath(dir)) continue;
  const auto canonDir = CommandLineTools::canonicalPath(dir);
  if (canonDir.isEmpty() || canonDir == canonicalBinDir) continue;
  for (const auto& name : CommandLineTools::commandNames()) {
   const auto candidatePath = QDir(dir).filePath(name);
   const QFileInfo info(candidatePath);
   if (!info.exists() || !info.isFile() || !info.isExecutable()) continue;
   const auto canonFile = CommandLineTools::canonicalPath(candidatePath);
   if (canonFile.isEmpty()) continue;
   if (!canonicalTarget.isEmpty() && canonFile == canonicalTarget) continue;
   if (canonFile == canonicalBinDir + '/' + name) continue;
   if (seenCanonical.contains(canonFile)) continue;
   seenCanonical << canonFile;
   found << QDir::cleanPath(candidatePath);
  }
 }
 return found;
}

QString canonicalParentFilePath(const QString& path) {
 if (path.isEmpty() || !QDir::isAbsolutePath(path)) return {};
 const auto clean = QDir::cleanPath(path);
 const QFileInfo info(clean);
 const auto leaf = info.fileName();
 if (leaf.isEmpty()) return {};
 const auto parent = CommandLineTools::canonicalPath(info.path());
 if (parent.isEmpty()) return {};
 return parent.endsWith('/') ? (parent + leaf) : (parent + '/' + leaf);
}

bool retireManagedShims(const Record& previous, const QString& canonicalBinDir,
                        CommandLineToolsResult& result, Record& remaining, Error& error) {
 bool allOk = true;
 for (const auto& name : CommandLineTools::commandNames()) {
  if (!previous.shims.contains(name)) continue;
  const auto recorded = previous.shims.value(name);
  QString candidate = canonicalParentFilePath(recorded.path);
  if (candidate.isEmpty() || !inspectPath(candidate).exists) {
   const auto fallback = canonicalBinDir + '/' + name;
   if (inspectPath(fallback).exists) candidate = fallback;
  }
  const auto before = inspectPath(candidate);
  if (!before.exists) continue;
  bool readOk = false;
  const auto bytes = readSmallRegular(candidate, &readOk);
  if (!readOk || !hasShimMarkers(bytes, name) || bytesHash(bytes) != recorded.hash) {
   // User replaced or edited this file: never delete it.
   result.preserved << candidate;
   result.preservedNames << name;
   continue;
  }
  if (!before.same(inspectPath(candidate)) || !QFile::remove(candidate)) {
   allOk = false;
   remaining.shims.insert(name, recorded);
   if (!error) {
    error = {"cli_path_io", putgd::strings::resident::command_line_tools::cannot_remove_command_shim(name, candidate),
             {{"path", candidate}, {"command", name}}};
   }
   continue;
  }
  result.removed << candidate;
 }
 return allOk;
}

bool saveOrRemoveRecord(const QString& ownedPath, const Record& next, Error& error) {
 if (next.shims.isEmpty()) {
  const auto id = inspectPath(ownedPath);
  if (id.exists && id.regular && id.mine) {
   if (!QFile::remove(ownedPath)) {
    if (!error) {
     error = {"cli_path_io", putgd::strings::resident::command_line_tools::cannot_update_record(ownedPath),
              {{"path", ownedPath}}};
    }
    return false;
   }
  }
  // Remove empty cli-path directory inside dataRoot if empty; ignore failure if non-empty.
  ::rmdir(QFile::encodeName(QFileInfo(ownedPath).path()).constData());
  return true;
 }
 if (!writeFileAtomic(ownedPath, recordBytes(next), dataMode)) {
  if (!error) {
   error = {"cli_path_io", putgd::strings::resident::command_line_tools::cannot_update_record(ownedPath),
            {{"path", ownedPath}}};
  }
  return false;
 }
 return true;
}

} // namespace

QStringList CommandLineTools::commandNames() {
 return {QStringLiteral("putgd"), QStringLiteral("putgd-cli")};
}

QString CommandLineTools::recordPath(const QString& dataRoot) {
 return QDir(QDir(dataRoot).filePath(QStringLiteral("cli-path"))).filePath(QStringLiteral("appimage.owned"));
}

QString CommandLineTools::canonicalPath(const QString& path) {
 if (path.isEmpty()) return {};
 const auto clean = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
 const auto direct = QFileInfo(clean).canonicalFilePath();
 if (!direct.isEmpty()) return direct;
 QString current = clean;
 QStringList tail;
 while (true) {
  const QFileInfo info(current);
  const auto resolved = info.canonicalFilePath();
  if (!resolved.isEmpty()) {
   QString out = resolved;
   for (auto i = tail.size() - 1; i >= 0; --i) {
    if (!out.endsWith('/')) out += '/';
    out += tail[i];
   }
   return QDir::cleanPath(out);
  }
  const auto parent = info.path();
  if (parent == current || parent.isEmpty()) return clean;
  tail.append(info.fileName());
  current = parent;
 }
}

bool CommandLineTools::isIsolatedSession(const QString& home, const QString& xdgConfigHome,
                                         const QString& xdgDataHome) {
 if (home.isEmpty() || !QDir::isAbsolutePath(home)) return true;
 const auto defaultConfig = canonicalPath(QDir(home).filePath(QStringLiteral(".config")));
 const auto defaultData = canonicalPath(QDir(home).filePath(QStringLiteral(".local/share")));
 if (!xdgConfigHome.isEmpty() && QDir::isAbsolutePath(xdgConfigHome) &&
     canonicalPath(xdgConfigHome) != defaultConfig) {
  return true;
 }
 if (!xdgDataHome.isEmpty() && QDir::isAbsolutePath(xdgDataHome) &&
     canonicalPath(xdgDataHome) != defaultData) {
  return true;
 }
 return false;
}

bool CommandLineTools::isDirectoryInPath(const QString& binDir, const QString& pathEnv) {
 const auto target = canonicalPath(binDir);
 if (target.isEmpty() || pathEnv.isEmpty()) return false;
 for (const auto& entry : pathEnv.split(':', Qt::SkipEmptyParts)) {
  if (!QDir::isAbsolutePath(entry)) continue;
  if (canonicalPath(entry) == target) return true;
 }
 return false;
}

QJsonObject CommandLineToolsResult::toJson() const {
 QJsonObject json{
  {"state", state},
  {"enabled", enabled},
  {"inPath", inPath},
  {"isolated", isolated},
  {"binDir", binDir},
  {"managed", QJsonArray::fromStringList(managed)},
  {"written", QJsonArray::fromStringList(written)},
  {"removed", QJsonArray::fromStringList(removed)},
  {"conflicts", QJsonArray::fromStringList(conflicts)},
  {"conflictNames", QJsonArray::fromStringList(conflictNames)},
  {"preserved", QJsonArray::fromStringList(preserved)},
  {"preservedNames", QJsonArray::fromStringList(preservedNames)},
  {"nativePaths", QJsonArray::fromStringList(nativePaths)},
 };
 if (!target.isEmpty()) json["target"] = target;
 if (error) json["error"] = error.toJson();
 return json;
}

CommandLineToolsResult CommandLineTools::apply(const CommandLineToolsContext& c) {
 CommandLineToolsResult result;
 result.enabled = c.enabled;
 result.isolated = c.isolated;

 const auto effectivePath = c.pathEnvSet ? c.pathEnv : qEnvironmentVariable("PATH");
 const auto rawBinDir = c.binDir.isEmpty() ? QDir(c.home).filePath(QStringLiteral(".local/bin")) : c.binDir;
 const auto canonicalHome = canonicalPath(c.home);
 const auto canonicalBinDir = canonicalPath(rawBinDir);
 result.binDir = canonicalBinDir;
 result.inPath = isDirectoryInPath(canonicalBinDir, effectivePath);

 const auto ownedPath = c.dataRoot.isEmpty() ? QString{} : recordPath(c.dataRoot);

 if (c.installation != QLatin1String("appimage")) {
  // When a native system install runs (outside an isolated session), retire any
  // untouched AppImage shims so ~/.local/bin never shadows /usr/bin/putgd or /usr/bin/putgd-cli.
  if ((!c.isolated || c.allowIsolated) && !ownedPath.isEmpty() && !canonicalBinDir.isEmpty()) {
   const auto previous = readRecord(ownedPath);
   if (!previous.shims.isEmpty()) {
    Record remaining;
    Error retireError;
    retireManagedShims(previous, canonicalBinDir, result, remaining, retireError);
    saveOrRemoveRecord(ownedPath, remaining, retireError);
    result.error = retireError;
   }
  }
  result.state = QStringLiteral("not_appimage");
  return result;
 }

 // Never touch ~/.local/bin in isolated test/lab sessions unless explicitly allowed.
 if (c.isolated && !c.allowIsolated) {
  result.state = QStringLiteral("skipped_isolated");
  return result;
 }

 for (const auto& root : {c.home, c.dataRoot, rawBinDir}) {
  if (root.isEmpty() || !QDir::isAbsolutePath(root) || !singleLine(root)) {
   result.state = QStringLiteral("error");
   result.error = {"cli_path_io", putgd::strings::resident::command_line_tools::needs_absolute_paths(), {}};
   return result;
  }
 }

 const auto previous = readRecord(ownedPath);

 if (!c.enabled) {
  Record remaining;
  retireManagedShims(previous, canonicalBinDir, result, remaining, result.error);
  saveOrRemoveRecord(ownedPath, remaining, result.error);
  result.state = result.error ? QStringLiteral("error") : QStringLiteral("disabled");
  return result;
 }

 const QFileInfo imageInfo(c.appImage);
 const auto canonicalTarget = (!c.appImage.isEmpty() && imageInfo.isAbsolute())
                                  ? canonicalPath(c.appImage)
                                  : QString{};

 // Never shadow a native/system install outside ~/.local/bin.
 result.nativePaths = detectNativeInstalls(c, canonicalBinDir, canonicalHome, canonicalTarget, effectivePath);
 if (!result.nativePaths.isEmpty()) {
  Record remaining;
  retireManagedShims(previous, canonicalBinDir, result, remaining, result.error);
  saveOrRemoveRecord(ownedPath, remaining, result.error);
  result.state = result.error ? QStringLiteral("error") : QStringLiteral("native_installed");
  return result;
 }

 if (canonicalTarget.isEmpty() || !singleLine(canonicalTarget)) {
  result.state = QStringLiteral("error");
  result.error = {"cli_path_appimage", putgd::strings::resident::command_line_tools::needs_running_appimage(),
                  {{"path", c.appImage}}};
  return result;
 }
 const QFileInfo targetInfo(canonicalTarget);
 if (!targetInfo.isFile() || !targetInfo.isExecutable()) {
  result.state = QStringLiteral("error");
  result.error = {"cli_path_appimage", putgd::strings::resident::command_line_tools::needs_running_appimage(),
                  {{"path", c.appImage}}};
  return result;
 }
 result.target = canonicalTarget;

 // Ensure ~/.local/bin exists and is owned by this user.
 const QFileInfo binInfo(canonicalBinDir);
 if (!binInfo.exists()) {
  if (!QDir().mkpath(canonicalBinDir)) {
   result.state = QStringLiteral("error");
   result.error = {"cli_path_io", putgd::strings::resident::command_line_tools::cannot_create_bin_dir(canonicalBinDir),
                   {{"path", canonicalBinDir}}};
   return result;
  }
 } else if (!binInfo.isDir() || binInfo.ownerId() != ::getuid()) {
  result.state = QStringLiteral("error");
  result.error = {"cli_path_io", putgd::strings::resident::command_line_tools::bin_dir_unavailable(canonicalBinDir),
                  {{"path", canonicalBinDir}}};
  return result;
 }

 Record next;
 next.image = canonicalTarget;

 for (const auto& name : commandNames()) {
  const auto shimPath = canonicalBinDir + '/' + name;
  // Never overwrite the running AppImage itself if someone named it ~/.local/bin/putgd.
  if (canonicalPath(shimPath) == canonicalTarget) {
   result.conflicts << shimPath;
   result.conflictNames << name;
   continue;
  }
  const auto wanted = shimBytes(name, canonicalTarget);
  const auto wantedHash = bytesHash(wanted);
  const auto before = inspectPath(shimPath);

  if (before.exists) {
   bool readOk = false;
   const auto current = readSmallRegular(shimPath, &readOk);
   const auto currentHash = readOk ? bytesHash(current) : QString{};
   const auto recorded = previous.shims.value(name);
   const bool matchesRecorded = !recorded.hash.isEmpty() && currentHash == recorded.hash &&
                                canonicalParentFilePath(recorded.path) == shimPath;
   const bool matchesWanted = currentHash == wantedHash;
   if (!readOk || !hasShimMarkers(current, name) || (!matchesRecorded && !matchesWanted)) {
    result.conflicts << shimPath;
    result.conflictNames << name;
    continue;
   }
   if (matchesWanted && (QFileInfo(shimPath).permissions() & modeBits) == programMode) {
    result.managed << shimPath;
    next.shims.insert(name, {name, wantedHash, shimPath});
    continue;
   }
   if (!before.same(inspectPath(shimPath))) {
    result.conflicts << shimPath;
    result.conflictNames << name;
    continue;
   }
  }

  if (!writeFileAtomic(shimPath, wanted, programMode)) {
   if (!result.error) {
    result.error = {"cli_path_io", putgd::strings::resident::command_line_tools::cannot_write_command_shim(name, shimPath),
                    {{"path", shimPath}, {"command", name}}};
   }
   if (previous.shims.contains(name)) next.shims.insert(name, previous.shims.value(name));
   continue;
  }
  result.written << shimPath;
  result.managed << shimPath;
  next.shims.insert(name, {name, wantedHash, shimPath});
 }

 saveOrRemoveRecord(ownedPath, next, result.error);

 if (result.error) {
  result.state = QStringLiteral("error");
 } else if (!result.conflicts.isEmpty()) {
  result.state = QStringLiteral("conflict");
 } else {
  result.state = QStringLiteral("active");
 }
 return result;
}

} // namespace putgd
