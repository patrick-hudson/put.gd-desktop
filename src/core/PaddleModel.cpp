#include "PaddleModel.h"
#include "PaddleModelManifest.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <vector>
#ifdef Q_OS_LINUX
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace putgd::paddleModel {
namespace {

QString trimmedPath(QString path) {
 while (path.size() > 1 && path.endsWith(QLatin1Char('/'))) path.chop(1);
 return path;
}

#ifdef Q_OS_LINUX
struct ScopedFd {
 int fd = -1;
 ScopedFd() = default;
 explicit ScopedFd(int raw) : fd(raw) {}
 ~ScopedFd() { reset(); }
 ScopedFd(const ScopedFd&) = delete;
 ScopedFd& operator=(const ScopedFd&) = delete;
 int release() {
  const int out = fd;
  fd = -1;
  return out;
 }
 void reset(int raw = -1) {
  if (fd >= 0) ::close(fd);
  fd = raw;
 }
};

QString resolvedPath(const QString& path) {
 char buffer[PATH_MAX + 1]{};
 if (!::realpath(QFile::encodeName(path).constData(), buffer)) return {};
 return QFile::decodeName(buffer);
}

struct Home {
 QString written, real;
};

bool lookupPasswd(uid_t uid, QString& outName, QString& outDir, gid_t& outGid) {
 long bufLen = ::sysconf(_SC_GETPW_R_SIZE_MAX);
 if (bufLen < 1024 || bufLen > 65536) bufLen = 4096;
 std::vector<char> buf(static_cast<size_t>(bufLen));
 struct passwd pwd{};
 struct passwd* res = nullptr;
 while (true) {
  const int rc = ::getpwuid_r(uid, &pwd, buf.data(), buf.size(), &res);
  if (rc == ERANGE && buf.size() < 1048576) {
   buf.resize(buf.size() * 2);
   continue;
  }
  if (rc != 0 || !res) return false;
  outName = res->pw_name ? QString::fromLocal8Bit(res->pw_name) : QString();
  outDir = res->pw_dir ? QFile::decodeName(res->pw_dir) : QString();
  outGid = res->pw_gid;
  return true;
 }
}

Home homeDirectory() {
 Home home;
 QString userName, pwDir;
 gid_t pwGid = 0;
 if (lookupPasswd(::getuid(), userName, pwDir, pwGid) && !pwDir.isEmpty()) {
  home.written = trimmedPath(pwDir);
  home.real = trimmedPath(resolvedPath(home.written));
 }
 return home;
}

bool coversHome(const QString& r, const Home& home) {
 return r == QLatin1String("/") || (!home.real.isEmpty() && (r == home.real || home.real.startsWith(r + QLatin1Char('/'))));
}

bool normalizeWalkPath(const QString& directory, QString& normPath, QString& walkPath, QStringList& walkParts, Home& home) {
 normPath.clear();
 walkPath.clear();
 walkParts.clear();
 const auto rawTrimmed = trimmedPath(directory);
 if (rawTrimmed.isEmpty() || !rawTrimmed.startsWith(QLatin1Char('/'))) return false;
 const auto rawParts = rawTrimmed.split(QLatin1Char('/'), Qt::SkipEmptyParts);
 if (rawParts.isEmpty() || rawParts.contains(QLatin1String("..")) || rawParts.contains(QLatin1String("."))) return false;
 normPath = QLatin1Char('/') + rawParts.join(QLatin1Char('/'));
 home = homeDirectory();
 walkPath = normPath;
 // Preserve Atomic Linux's home-directory alias (/home/user -> /var/home/user)
 // while rejecting symlinks in every other component.
 if (!home.written.isEmpty() && !home.real.isEmpty() && home.written != home.real) {
  if (normPath == home.written) return false;
  if (normPath.startsWith(home.written + QLatin1Char('/'))) {
   walkPath = home.real + normPath.mid(home.written.size());
  }
 }
 walkParts = walkPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
 if (walkParts.isEmpty() || walkParts.contains(QLatin1String("..")) || walkParts.contains(QLatin1String("."))) return false;
 walkPath = QLatin1Char('/') + walkParts.join(QLatin1Char('/'));
 if (coversHome(walkPath, home)) return false;
 return true;
}

bool isUserPrivateGroup(gid_t gid) {
 if (gid != ::getegid()) return false;
 long bufLen = ::sysconf(_SC_GETGR_R_SIZE_MAX);
 if (bufLen < 1024 || bufLen > 65536) bufLen = 4096;
 std::vector<char> buf(static_cast<size_t>(bufLen));
 struct group grp{};
 struct group* gr = nullptr;
 while (true) {
  const int rc = ::getgrgid_r(gid, &grp, buf.data(), buf.size(), &gr);
  if (rc == ERANGE && buf.size() < 1048576) {
   buf.resize(buf.size() * 2);
   continue;
  }
  if (rc != 0 || !gr || !gr->gr_name) return false;
  break;
 }
 if (gr->gr_mem && gr->gr_mem[0] != nullptr) return false;
 QString userName, pwDir;
 gid_t pwGid = 0;
 if (!lookupPasswd(::geteuid(), userName, pwDir, pwGid) || pwGid != gid || userName.isEmpty()) return false;
 return QString::fromLocal8Bit(gr->gr_name) == userName;
}

bool ownedAndPrivate(const struct stat& st) {
 if (st.st_uid != ::geteuid()) return false;
 if ((st.st_mode & S_IWOTH) != 0) return false;
 if ((st.st_mode & S_IWGRP) != 0 && !isUserPrivateGroup(st.st_gid)) return false;
 return true;
}

bool verifyFdPath(int fd, const QString& walkPath, const QString& normPath, const Home& home, QString& canonicalPath, bool checkOwnership) {
 struct stat st{};
 if (::fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
 if (checkOwnership && !ownedAndPrivate(st)) return false;
 char fdBuf[PATH_MAX + 1]{};
 const QByteArray procLink = QByteArrayLiteral("/proc/self/fd/") + QByteArray::number(fd);
 const ssize_t n = ::readlink(procLink.constData(), fdBuf, PATH_MAX);
 if (n <= 0 || n >= PATH_MAX) return false;
 fdBuf[n] = '\0';
 const QString resolved = trimmedPath(QFile::decodeName(QByteArray(fdBuf, int(n))));
 if (resolved.isEmpty() || !resolved.startsWith(QLatin1Char('/')) ||
     resolved.endsWith(QLatin1String(" (deleted)")) ||
     resolved != walkPath || coversHome(resolved, home)) {
  return false;
 }
 if (!home.real.isEmpty() && resolved.startsWith(home.real + QLatin1Char('/'))) {
  const bool underWritten = !home.written.isEmpty() && normPath.startsWith(home.written + QLatin1Char('/'));
  const bool underReal = normPath.startsWith(home.real + QLatin1Char('/'));
  if (!underWritten && !underReal) return false;
 }
 canonicalPath = resolved;
 return true;
}

QSet<QString> allowedPackNames(const Pack& pack, bool includeParts, bool allowRetired) {
 QSet<QString> names;
 names.insert(QString::fromLatin1(ownerSentinel));
 for (const auto& f : pack.files) {
  names.insert(f.fileName);
  if (includeParts) names.insert(f.fileName + QStringLiteral(".part"));
 }
 // Only allow retired pack filenames when the target directory itself carries
 // a validated retired-pack owner sentinel (Sol Round 1 #1).
 if (allowRetired && pack.id == QLatin1String(paddleManifest::packId)) {
  for (std::size_t i = 0; i < paddleManifest::retiredFileNameCount; ++i) {
   const QString retired = QString::fromLatin1(paddleManifest::retiredFileNames[i]);
   names.insert(retired);
   if (includeParts) names.insert(retired + QStringLiteral(".part"));
  }
 }
 return names;
}

bool isExactHex12(const QString& suffix) {
 if (suffix.size() != 12) return false;
 for (const QChar c : suffix) {
  const ushort u = c.unicode();
  if (!((u >= '0' && u <= '9') || (u >= 'a' && u <= 'f'))) return false;
 }
 return true;
}

bool validGeneratedStageName(const QString& name, const char* prefix, const QString& leaf) {
 const QString expected = leaf.isEmpty()
                              ? QString::fromLatin1(prefix)
                              : (QString::fromLatin1(prefix) + leaf + QLatin1Char('-'));
 if (!name.startsWith(expected)) return false;
 return isExactHex12(name.mid(expected.size()));
}

bool readOwnerSentinelId(int dirFd, QByteArray& outId) {
 outId.clear();
 ScopedFd sfd(::openat(dirFd, ownerSentinel, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
 if (sfd.fd < 0) return false;
 struct stat st{};
 if (::fstat(sfd.fd, &st) != 0 || !S_ISREG(st.st_mode) || !ownedAndPrivate(st) || st.st_size <= 0 || st.st_size > 256) {
  return false;
 }
 char buf[257]{};
 qint64 total = 0;
 while (total < st.st_size) {
  const ssize_t n = ::read(sfd.fd, buf + total, size_t(st.st_size - total));
  if (n < 0) {
   if (errno == EINTR) continue;
   return false;
  }
  if (n == 0) break;
  total += n;
 }
 if (total != st.st_size) return false;
 outId = QByteArray(buf, int(total)).trimmed();
 return !outId.isEmpty();
}

bool isRetiredPackId(const QByteArray& id) {
 for (std::size_t i = 0; i < paddleManifest::retiredPackIdCount; ++i) {
  if (id == paddleManifest::retiredPackIds[i]) return true;
 }
 return false;
}

bool verifyOwnerSentinel(int dirFd, const Pack& pack, bool* outRetiredOwner = nullptr) {
 if (outRetiredOwner) *outRetiredOwner = false;
 QByteArray content;
 if (!readOwnerSentinelId(dirFd, content)) return false;
 if (content == pack.id.toUtf8()) return true;
 if (pack.id == QLatin1String(paddleManifest::packId) && isRetiredPackId(content)) {
  if (outRetiredOwner) *outRetiredOwner = true;
  return true;
 }
 return false;
}

bool isRetiredOwnedDir(int dirFd, const Pack& pack) {
 bool retired = false;
 return verifyOwnerSentinel(dirFd, pack, &retired) && retired;
}

// Safely remove ONLY manifest-owned files (and optional `.part` files + owner
// sentinel) inside an owned staging/pack directory, refusing if anything else
// is present. When `requireSentinel` is true (Sol S4), also requires a valid
// `.putgd-pack-owner` file matching `pack.id` (or a retired pack ID for the
// default pack). Retired filenames are permitted ONLY when the directory's own
// validated sentinel identifies a retired pack. Never recurses into subdirectories.
bool removeOwnedPackDirAt(int parentFd, const QString& dirName, const Pack& pack, bool allowParts, bool requireSentinel, QString* unexpectedOut = nullptr) {
 const QByteArray encoded = QFile::encodeName(dirName);
 struct stat lst{};
 if (::fstatat(parentFd, encoded.constData(), &lst, AT_SYMLINK_NOFOLLOW) != 0) {
  return errno == ENOENT;
 }
 if (S_ISLNK(lst.st_mode) || !S_ISDIR(lst.st_mode) || !ownedAndPrivate(lst)) return false;

 ScopedFd dirFd(::openat(parentFd, encoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
 if (dirFd.fd < 0) return false;
 struct stat st{};
 if (::fstat(dirFd.fd, &st) != 0 || !S_ISDIR(st.st_mode) || !ownedAndPrivate(st)) return false;

 bool retiredOwner = false;
 const bool hasValidSentinel = verifyOwnerSentinel(dirFd.fd, pack, &retiredOwner);
 if (requireSentinel && !hasValidSentinel) return false;

 const QSet<QString> allowed = allowedPackNames(pack, allowParts, retiredOwner);
 QStringList toUnlink;
 const int dupFd = ::dup(dirFd.fd);
 if (dupFd < 0) return false;
 DIR* dir = ::fdopendir(dupFd);
 if (!dir) {
  ::close(dupFd);
  return false;
 }
 ::rewinddir(dir);
 while (true) {
  errno = 0;
  struct dirent* entry = ::readdir(dir);
  if (!entry) {
   if (errno != 0) {
    ::closedir(dir);
    return false;
   }
   break;
  }
  const char* name = entry->d_name;
  if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) continue;
  const QString qname = QFile::decodeName(name);
  if (!allowed.contains(qname)) {
   if (unexpectedOut) *unexpectedOut = qname;
   ::closedir(dir);
   return false;
  }
  struct stat est{};
  if (::fstatat(dirFd.fd, name, &est, AT_SYMLINK_NOFOLLOW) != 0 || S_ISLNK(est.st_mode) || !S_ISREG(est.st_mode) || !ownedAndPrivate(est)) {
   if (unexpectedOut) *unexpectedOut = qname;
   ::closedir(dir);
   return false;
  }
  toUnlink.append(qname);
 }
 ::closedir(dir);

 for (const auto& name : toUnlink) {
  const QByteArray e = QFile::encodeName(name);
  if (::unlinkat(dirFd.fd, e.constData(), 0) != 0 && errno != ENOENT) return false;
 }
 dirFd.reset();
 return ::unlinkat(parentFd, encoded.constData(), AT_REMOVEDIR) == 0 || errno == ENOENT;
}

bool hasVersionedOrtIn(const QString& dirPath) {
 const QDir dir(dirPath);
 if (!dir.exists()) return false;
 const QRegularExpression re(QStringLiteral("^libonnxruntime\\.so\\.1\\.(\\d+)$"));
 for (const auto& name : dir.entryList(QStringList{QStringLiteral("libonnxruntime.so.1.*")}, QDir::Files | QDir::Readable)) {
  const auto match = re.match(name);
  if (!match.hasMatch()) continue;
  bool ok = false;
  const int minor = match.captured(1).toInt(&ok);
  if (ok && minor >= 21) return true;
 }
 return false;
}

bool hashFileFd(int fd, qint64 expectedBytes, QString& outHex, const std::function<bool()>& isCancelled = {}, bool* cancelled = nullptr) {
 if (cancelled) *cancelled = false;
 QCryptographicHash hash(QCryptographicHash::Sha256);
 char buf[65536];
 qint64 total = 0;
 while (true) {
  if (isCancelled && isCancelled()) {
   if (cancelled) *cancelled = true;
   return false;
  }
  const ssize_t n = ::read(fd, buf, sizeof(buf));
  if (n < 0) {
   if (errno == EINTR) continue;
   return false;
  }
  if (n == 0) break;
  total += n;
  if (total > expectedBytes) return false;
  hash.addData(QByteArrayView(buf, n));
 }
 if (total != expectedBytes) return false;
 outHex = QString::fromLatin1(hash.result().toHex());
 return true;
}

int openSafeDirectoryImpl(const QString& directory, QString& canonicalPath, bool checkOwnership, bool checkParentOwnership, bool* missing, QString* reason) {
 canonicalPath.clear();
 if (missing) *missing = false;
 if (reason) reason->clear();
 QString normPath, walkPath;
 QStringList walkParts;
 Home home;
 if (!normalizeWalkPath(directory, normPath, walkPath, walkParts, home)) {
  if (reason) *reason = QStringLiteral("invalid_path");
  return -1;
 }
 ScopedFd dirFd(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
 if (dirFd.fd < 0) {
  if (reason) *reason = QStringLiteral("open_root_failed");
  return -1;
 }
 for (qsizetype i = 0; i < walkParts.size(); ++i) {
  const QByteArray encoded = QFile::encodeName(walkParts[i]);
  const int next = ::openat(dirFd.fd, encoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (next < 0) {
   if (errno == ENOENT) {
    if (missing) *missing = true;
    if (reason) *reason = QStringLiteral("missing");
   } else if (errno == ELOOP || errno == ENOTDIR) {
    if (reason) *reason = QStringLiteral("symlink_or_not_directory");
   } else {
    if (reason) *reason = QStringLiteral("open_failed");
   }
   return -1;
  }
  dirFd.reset(next);
  // Sol S3: when inspecting/opening a leaf model directory, also verify its
  // immediate parent directory is owned and private.
  if (checkParentOwnership && walkParts.size() >= 2 && i == walkParts.size() - 2) {
   struct stat pst{};
   if (::fstat(dirFd.fd, &pst) != 0 || !S_ISDIR(pst.st_mode) || !ownedAndPrivate(pst)) {
    if (reason) *reason = QStringLiteral("unsafe_parent_directory");
    return -1;
   }
  }
 }
 if (!verifyFdPath(dirFd.fd, walkPath, normPath, home, canonicalPath, checkOwnership)) {
  if (reason) *reason = QStringLiteral("unsafe_directory");
  return -1;
 }
 return dirFd.release();
}

int ensureSafeDirectoryImpl(const QString& directory, QString& canonicalPath, bool checkOwnership, bool checkParentOwnership, Error& error) {
 canonicalPath.clear();
 error = {};
 QString normPath, walkPath;
 QStringList walkParts;
 Home home;
 if (!normalizeWalkPath(directory, normPath, walkPath, walkParts, home)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model folder path is not valid."), {}};
  return -1;
 }
 ScopedFd dirFd(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
 if (dirFd.fd < 0) {
  error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't open the filesystem root."), {}};
  return -1;
 }
 for (qsizetype i = 0; i < walkParts.size(); ++i) {
  const QByteArray encoded = QFile::encodeName(walkParts[i]);
  int next = ::openat(dirFd.fd, encoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (next < 0 && errno == ENOENT) {
   if (::mkdirat(dirFd.fd, encoded.constData(), 0700) != 0 && errno != EEXIST) {
    error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't create the PaddleOCR model folder."), {}};
    return -1;
   }
   next = ::openat(dirFd.fd, encoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  }
  if (next < 0) {
   if (errno == ELOOP || errno == ENOTDIR) {
    error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model folder path contains a symbolic link or non-directory."), {}};
   } else {
    error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't open the PaddleOCR model folder."), {}};
   }
   return -1;
  }
  dirFd.reset(next);
  if (checkParentOwnership && walkParts.size() >= 2 && i == walkParts.size() - 2) {
   struct stat pst{};
   if (::fstat(dirFd.fd, &pst) != 0 || !S_ISDIR(pst.st_mode) || !ownedAndPrivate(pst)) {
    error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model parent folder failed safety and ownership checks."), {}};
    return -1;
   }
  }
 }
 if (!verifyFdPath(dirFd.fd, walkPath, normPath, home, canonicalPath, checkOwnership)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model folder failed safety and ownership checks."), {}};
  return -1;
 }
 return dirFd.release();
}
#endif

} // namespace

qint64 Pack::totalBytes() const {
 qint64 sum = 0;
 for (const auto& file : files) sum += file.bytes;
 return sum;
}

QJsonObject Pack::toJson() const {
 QJsonArray fileArray;
 for (const auto& file : files) {
  fileArray.append(QJsonObject{
      {QStringLiteral("name"), file.fileName},
      {QStringLiteral("bytes"), double(file.bytes)},
      {QStringLiteral("sha256"), file.sha256},
  });
 }
 QJsonArray langArray;
 for (const auto& lang : languages) langArray.append(lang);
 return QJsonObject{
     {QStringLiteral("id"), id},
     {QStringLiteral("name"), name},
     {QStringLiteral("license"), license},
     {QStringLiteral("languages"), langArray},
     {QStringLiteral("totalBytes"), double(totalBytes())},
     {QStringLiteral("files"), fileArray},
 };
}

QJsonObject Status::toJson() const {
 QJsonArray missingArray;
 for (const auto& f : missingFiles) missingArray.append(f);
 QJsonArray invalidArray;
 for (const auto& f : invalidFiles) invalidArray.append(f);
 QJsonObject obj{
     {QStringLiteral("state"), state},
     {QStringLiteral("installed"), installed},
     {QStringLiteral("verified"), verified},
     {QStringLiteral("directoryExists"), directoryExists},
     {QStringLiteral("bytes"), double(bytes)},
     {QStringLiteral("totalBytes"), double(totalBytes)},
     {QStringLiteral("missingFiles"), missingArray},
     {QStringLiteral("invalidFiles"), invalidArray},
 };
 if (!error.isEmpty()) obj[QStringLiteral("error")] = error;
 return obj;
}

const Pack& defaultPack() {
 static const Pack pack = [] {
  Pack p;
  p.id = QString::fromLatin1(paddleManifest::packId);
  p.name = QString::fromLatin1(paddleManifest::packName);
  p.license = QString::fromLatin1(paddleManifest::packLicense);
  for (std::size_t i = 0; i < paddleManifest::supportedLanguageCount; ++i) {
   p.languages.append(QString::fromLatin1(paddleManifest::supportedLanguages[i]));
  }
  for (std::size_t i = 0; i < paddleManifest::entryCount; ++i) {
   const auto& e = paddleManifest::entries[i];
   p.files.append(FileSpec{
       QString::fromLatin1(e.fileName),
       QString::fromLatin1(e.url),
       qint64(e.bytes),
       QString::fromLatin1(e.sha256),
   });
  }
  return p;
 }();
 return pack;
}

QString defaultDirectory() {
 const QString xdg = qEnvironmentVariable("XDG_DATA_HOME").trimmed();
 if (!xdg.isEmpty() && QDir::isAbsolutePath(xdg)) {
  return QDir::cleanPath(xdg + QStringLiteral("/putgd/models/paddleocr"));
 }
 return QDir::cleanPath(QDir::homePath() + QStringLiteral("/.local/share/putgd/models/paddleocr"));
}

QString displayDirectory(const QString& directory) {
 if (QDir::cleanPath(directory) != defaultDirectory()) return QStringLiteral("the PaddleOCR model folder");
 const QString xdg = qEnvironmentVariable("XDG_DATA_HOME").trimmed();
 return !xdg.isEmpty() && QDir::isAbsolutePath(xdg) ? QStringLiteral("$XDG_DATA_HOME/putgd/models/paddleocr")
                                                    : QStringLiteral("~/.local/share/putgd/models/paddleocr");
}

bool isOwnedAndPrivate(unsigned int uid, unsigned int gid, unsigned int mode) {
#ifndef Q_OS_LINUX
 Q_UNUSED(uid);
 Q_UNUSED(gid);
 Q_UNUSED(mode);
 return false;
#else
 struct stat st{};
 st.st_uid = uid_t(uid);
 st.st_gid = gid_t(gid);
 st.st_mode = mode_t(mode);
 return ownedAndPrivate(st);
#endif
}

bool splitParentAndLeaf(const QString& directory, QString& parentDir, QString& leafName, QString* reason) {
 parentDir.clear();
 leafName.clear();
 if (reason) reason->clear();
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 if (reason) *reason = QStringLiteral("unsupported_platform");
 return false;
#else
 QString normPath, walkPath;
 QStringList walkParts;
 Home home;
 if (!normalizeWalkPath(directory, normPath, walkPath, walkParts, home) || walkParts.size() < 2) {
  if (reason) *reason = QStringLiteral("invalid_path");
  return false;
 }
 leafName = walkParts.takeLast();
 if (leafName.isEmpty() || leafName == QLatin1String(".") || leafName == QLatin1String("..") || leafName.contains(QLatin1Char('/'))) {
  leafName.clear();
  if (reason) *reason = QStringLiteral("invalid_leaf");
  return false;
 }
 parentDir = QLatin1Char('/') + walkParts.join(QLatin1Char('/'));
 // Refuse when parent itself covers "/" or home directory directly (e.g. /home/user/paddleocr).
 if (coversHome(parentDir, home)) {
  parentDir.clear();
  leafName.clear();
  if (reason) *reason = QStringLiteral("unsafe_parent");
  return false;
 }
 return true;
#endif
}

ModelLock::~ModelLock() { release(); }

ModelLock::ModelLock(ModelLock&& other) noexcept
    : parentFd_(other.parentFd_),
      lockFd_(other.lockFd_),
      readLockFd_(other.readLockFd_),
      canonicalParent_(std::move(other.canonicalParent_)),
      leafName_(std::move(other.leafName_)) {
 other.parentFd_ = -1;
 other.lockFd_ = -1;
 other.readLockFd_ = -1;
}

ModelLock& ModelLock::operator=(ModelLock&& other) noexcept {
 if (this != &other) {
  release();
  parentFd_ = other.parentFd_;
  lockFd_ = other.lockFd_;
  readLockFd_ = other.readLockFd_;
  canonicalParent_ = std::move(other.canonicalParent_);
  leafName_ = std::move(other.leafName_);
  other.parentFd_ = -1;
  other.lockFd_ = -1;
  other.readLockFd_ = -1;
 }
 return *this;
}

void ModelLock::releaseReaderFence() {
#ifdef Q_OS_LINUX
 if (readLockFd_ >= 0) {
  ::flock(readLockFd_, LOCK_UN);
  ::close(readLockFd_);
  readLockFd_ = -1;
 }
#endif
}

void ModelLock::release() {
 releaseReaderFence();
#ifdef Q_OS_LINUX
 if (lockFd_ >= 0) {
  ::flock(lockFd_, LOCK_UN);
  ::close(lockFd_);
  lockFd_ = -1;
 }
 if (parentFd_ >= 0) {
  ::close(parentFd_);
  parentFd_ = -1;
 }
#endif
 canonicalParent_.clear();
 leafName_.clear();
}

bool ModelLock::acquireReaderFence(Error& error,
                                   int timeoutMs,
                                   const std::function<bool()>& isCancelled,
                                   const std::function<void()>& onContended) {
 error = {};
#ifndef Q_OS_LINUX
 Q_UNUSED(timeoutMs);
 Q_UNUSED(isCancelled);
 Q_UNUSED(onContended);
 error = {QStringLiteral("ocr_model_unsupported"), QStringLiteral("PaddleOCR model management is only available on Linux."), {}};
 return false;
#else
 if (!locked() || parentFd_ < 0 || leafName_.isEmpty()) {
  error = {QStringLiteral("ocr_model_io"), QStringLiteral("Model lock must be held before acquiring the reader fence."), {}};
  return false;
 }
 if (readLockFd_ >= 0) return true;
 const QString lockName = QStringLiteral(".putgd-rd-") + leafName_ + QStringLiteral(".lock");
 const QByteArray lockEncoded = QFile::encodeName(lockName);
 ScopedFd rfd(::openat(parentFd_, lockEncoded.constData(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
 if (rfd.fd < 0) {
  if (errno == ELOOP) {
   error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("Refused to follow a symbolic link at the model reader lock file."), {}};
  } else {
   error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't open the PaddleOCR model reader lock file."), {}};
  }
  return false;
 }
 struct stat lst{};
 if (::fstat(rfd.fd, &lst) != 0 || !S_ISREG(lst.st_mode) || !ownedAndPrivate(lst)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model reader lock file failed ownership checks."), {}};
  return false;
 }
 const QDeadlineTimer deadline(qMax(0, timeoutMs));
 bool notifiedContended = false;
 while (true) {
  if (isCancelled && isCancelled()) {
   error = {QStringLiteral("cancelled"), QStringLiteral("Model operation cancelled."), {}};
   return false;
  }
  if (::flock(rfd.fd, LOCK_EX | LOCK_NB) == 0) break;
  if (errno == EINTR) continue;
  if (errno != EWOULDBLOCK && errno != EAGAIN) {
   error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't acquire the PaddleOCR model reader fence."), {}};
   return false;
  }
  if (onContended && !notifiedContended) {
   notifiedContended = true;
   onContended();
  }
  if (deadline.hasExpired()) {
   error = {QStringLiteral("ocr_model_busy"), QStringLiteral("PaddleOCR text recognition is currently reading the model pack; try again in a moment."), {}};
   return false;
  }
  QThread::msleep(10);
 }
 struct stat cur{};
 if (::fstatat(parentFd_, lockEncoded.constData(), &cur, AT_SYMLINK_NOFOLLOW) != 0 ||
     cur.st_dev != lst.st_dev || cur.st_ino != lst.st_ino) {
  ::flock(rfd.fd, LOCK_UN);
  error = {QStringLiteral("ocr_model_busy"), QStringLiteral("The PaddleOCR model reader lock changed while acquiring it."), {}};
  return false;
 }
 readLockFd_ = rfd.release();
 return true;
#endif
}

bool ModelLock::acquire(const QString& directory, bool createParent, Error& error, bool* missingParent) {
 release();
 error = {};
 if (missingParent) *missingParent = false;
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 Q_UNUSED(createParent);
 error = {QStringLiteral("ocr_model_unsupported"), QStringLiteral("PaddleOCR model management is only available on Linux."), {}};
 return false;
#else
 QString parentDir, leaf;
 QString reason;
 if (!splitParentAndLeaf(directory, parentDir, leaf, &reason)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model folder path is not valid."), {{QStringLiteral("reason"), reason}}};
  return false;
 }
 ScopedFd pfd;
 QString canonicalParent;
 if (createParent) {
  // Sol S3: require the model parent directory itself to be owned and private
  // before creating or acquiring its lock file.
  pfd.reset(ensureSafeDirectoryImpl(parentDir, canonicalParent, true, false, error));
  if (pfd.fd < 0) return false;
 } else {
  bool missing = false;
  QString openReason;
  pfd.reset(openSafeDirectoryImpl(parentDir, canonicalParent, true, false, &missing, &openReason));
  if (pfd.fd < 0) {
   if (missing) {
    if (missingParent) *missingParent = true;
    return false;
   }
   error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model parent folder failed safety checks."), {{QStringLiteral("reason"), openReason}}};
   return false;
  }
 }

 const QString lockName = QStringLiteral(".putgd-mut-") + leaf + QStringLiteral(".lock");
 const QByteArray lockEncoded = QFile::encodeName(lockName);
 ScopedFd lfd(::openat(pfd.fd, lockEncoded.constData(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
 if (lfd.fd < 0) {
  if (errno == ELOOP) {
   error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("Refused to follow a symbolic link at the model lock file."), {}};
  } else {
   error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't open the PaddleOCR model lock file."), {}};
  }
  return false;
 }
 struct stat lst{};
 if (::fstat(lfd.fd, &lst) != 0 || !S_ISREG(lst.st_mode) || !ownedAndPrivate(lst)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model lock file failed ownership checks."), {}};
  return false;
 }
 if (::flock(lfd.fd, LOCK_EX | LOCK_NB) != 0) {
  if (errno == EWOULDBLOCK || errno == EAGAIN) {
   error = {QStringLiteral("ocr_model_busy"), QStringLiteral("Another PaddleOCR model operation is already running."), {}};
  } else {
   error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't lock the PaddleOCR model folder."), {}};
  }
  return false;
 }
 struct stat cur{};
 if (::fstatat(pfd.fd, lockEncoded.constData(), &cur, AT_SYMLINK_NOFOLLOW) != 0 ||
     cur.st_dev != lst.st_dev || cur.st_ino != lst.st_ino) {
  error = {QStringLiteral("ocr_model_busy"), QStringLiteral("The PaddleOCR model lock changed while acquiring it."), {}};
  return false;
 }

 parentFd_ = pfd.release();
 lockFd_ = lfd.release();
 canonicalParent_ = canonicalParent;
 leafName_ = leaf;
 return true;
#endif
}

int openSafeDirectory(const QString& directory, QString& canonicalPath, bool* missing, QString* reason) {
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 canonicalPath.clear();
 if (missing) *missing = false;
 if (reason) *reason = QStringLiteral("unsupported_platform");
 return -1;
#else
 return openSafeDirectoryImpl(directory, canonicalPath, true, true, missing, reason);
#endif
}

int ensureSafeDirectory(const QString& directory, QString& canonicalPath, Error& error) {
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 canonicalPath.clear();
 error = {QStringLiteral("ocr_model_unsupported"), QStringLiteral("PaddleOCR model management is only available on Linux."), {}};
 return -1;
#else
 return ensureSafeDirectoryImpl(directory, canonicalPath, true, true, error);
#endif
}

bool directoryHasOnlyPackFiles(int dirFd, const Pack& pack, QString* unexpected) {
 if (unexpected) unexpected->clear();
#ifndef Q_OS_LINUX
 Q_UNUSED(dirFd);
 Q_UNUSED(pack);
 return false;
#else
 if (dirFd < 0) return false;
 struct stat st{};
 if (::fstat(dirFd, &st) != 0 || !S_ISDIR(st.st_mode) || !ownedAndPrivate(st)) {
  if (unexpected) *unexpected = QStringLiteral("<ownership>");
  return false;
 }
 const bool retiredOwner = isRetiredOwnedDir(dirFd, pack);
 const QSet<QString> allowed = allowedPackNames(pack, false, retiredOwner);
 const int dupFd = ::dup(dirFd);
 if (dupFd < 0) return false;
 DIR* dir = ::fdopendir(dupFd);
 if (!dir) {
  ::close(dupFd);
  return false;
 }
 ::rewinddir(dir);
 while (true) {
  errno = 0;
  struct dirent* entry = ::readdir(dir);
  if (!entry) {
   if (errno != 0) {
    ::closedir(dir);
    return false;
   }
   break;
  }
  const char* name = entry->d_name;
  if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) continue;
  const QString qname = QFile::decodeName(name);
  if (!allowed.contains(qname)) {
   if (unexpected) *unexpected = qname;
   ::closedir(dir);
   return false;
  }
  struct stat est{};
  if (::fstatat(dirFd, name, &est, AT_SYMLINK_NOFOLLOW) != 0 || S_ISLNK(est.st_mode) || !S_ISREG(est.st_mode) || !ownedAndPrivate(est)) {
   if (unexpected) *unexpected = qname;
   ::closedir(dir);
   return false;
  }
 }
 ::closedir(dir);
 return true;
#endif
}

Status inspect(const QString& directory,
               bool verifyHashes,
               const Pack& pack,
               const std::function<bool()>& isCancelled,
               int lockTimeoutMs,
               const std::function<void()>& onLockContended) {
 Status out;
 out.totalBytes = pack.totalBytes();
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 Q_UNUSED(verifyHashes);
 Q_UNUSED(isCancelled);
 Q_UNUSED(lockTimeoutMs);
 Q_UNUSED(onLockContended);
 out.state = QStringLiteral("missing");
 for (const auto& f : pack.files) out.missingFiles.append(f.fileName);
 return out;
#else
 if (isCancelled && isCancelled()) {
  out.state = QStringLiteral("unsafe");
  out.error = QStringLiteral("cancelled");
  return out;
 }
 QString parentDir, leaf, splitReason;
 if (!splitParentAndLeaf(directory, parentDir, leaf, &splitReason)) {
  out.state = QStringLiteral("unsafe");
  out.error = splitReason.isEmpty() ? QStringLiteral("invalid_path") : splitReason;
  return out;
 }
 bool missingParent = false;
 QString parentReason, canonicalParent;
 ScopedFd parentFd(openSafeDirectoryImpl(parentDir, canonicalParent, true, false, &missingParent, &parentReason));
 if (parentFd.fd < 0) {
  if (missingParent) {
   out.state = QStringLiteral("missing");
   for (const auto& f : pack.files) out.missingFiles.append(f.fileName);
  } else {
   out.state = QStringLiteral("unsafe");
   out.error = parentReason.isEmpty() ? QStringLiteral("unsafe_parent_directory") : parentReason;
  }
  return out;
 }

 // Sol R4 #1 / R5 #1: always open the reader lock non-blocking (`O_NONBLOCK`),
 // validate regular-file type + ownership, and REQUIRE successful shared-lock
 // acquisition before inspecting any existing pack (never inspect unfenced).
 const QByteArray leafEncoded = QFile::encodeName(leaf);
 ScopedFd readLockFd;
 {
  const QByteArray lockName = QByteArrayLiteral(".putgd-rd-") + leafEncoded + QByteArrayLiteral(".lock");
  ScopedFd rfd(::openat(parentFd.fd, lockName.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if (rfd.fd < 0 && errno == ENOENT) {
   // If the leaf itself does not exist either, report missing without trying to
   // create a lock file inside an empty or read-only parent directory.
   struct stat preLeaf{};
   if (::fstatat(parentFd.fd, leafEncoded.constData(), &preLeaf, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT) {
    out.state = QStringLiteral("missing");
    for (const auto& f : pack.files) out.missingFiles.append(f.fileName);
    return out;
   }
   ScopedFd created(::openat(parentFd.fd, lockName.constData(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
   created.reset();
   rfd.reset(::openat(parentFd.fd, lockName.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  }
  if (rfd.fd < 0) {
   out.state = QStringLiteral("unsafe");
   out.error = (errno == ELOOP) ? QStringLiteral("unsafe_reader_lock") : QStringLiteral("reader_lock_failed");
   return out;
  }
  struct stat lst{};
  if (::fstat(rfd.fd, &lst) != 0 || !S_ISREG(lst.st_mode) || !ownedAndPrivate(lst)) {
   out.state = QStringLiteral("unsafe");
   out.error = QStringLiteral("unsafe_reader_lock");
   return out;
  }
  // Sol R6 #1: BOTH synchronous and background verification use bounded,
  // cancellation-aware nonblocking flock polling so neither resident shutdown
  // nor cancellation can ever hang indefinitely behind a held reader fence.
  const int effectiveTimeoutMs = lockTimeoutMs >= 0 ? lockTimeoutMs : (verifyHashes ? 5000 : 250);
  const QDeadlineTimer deadline(qMax(0, effectiveTimeoutMs));
  bool locked = false;
  bool notifiedContended = false;
  while (true) {
   if (isCancelled && isCancelled()) {
    out.state = QStringLiteral("unsafe");
    out.error = QStringLiteral("cancelled");
    return out;
   }
   if (::flock(rfd.fd, LOCK_SH | LOCK_NB) == 0) {
    locked = true;
    break;
   }
   if (errno == EINTR) continue;
   if (errno != EWOULDBLOCK && errno != EAGAIN) break;
   if (onLockContended && !notifiedContended) {
    notifiedContended = true;
    onLockContended();
   }
   if (deadline.hasExpired()) break;
   QThread::msleep(5);
  }
  if (!locked) {
   out.state = QStringLiteral("unsafe");
   out.error = QStringLiteral("reader_lock_busy");
   return out;
  }
  struct stat cur{};
  if (::fstatat(parentFd.fd, lockName.constData(), &cur, AT_SYMLINK_NOFOLLOW) != 0 ||
      cur.st_dev != lst.st_dev || cur.st_ino != lst.st_ino) {
   ::flock(rfd.fd, LOCK_UN);
   out.state = QStringLiteral("unsafe");
   out.error = QStringLiteral("reader_lock_changed");
   return out;
  }
  readLockFd.reset(rfd.release());
 }

 ScopedFd dirFd(::openat(parentFd.fd, leafEncoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
 if (dirFd.fd < 0) {
  if (errno == ENOENT) {
   out.state = QStringLiteral("missing");
   for (const auto& f : pack.files) out.missingFiles.append(f.fileName);
  } else if (errno == ELOOP || errno == ENOTDIR) {
   out.state = QStringLiteral("unsafe");
   out.error = QStringLiteral("symlink_or_not_directory");
  } else {
   out.state = QStringLiteral("unsafe");
   out.error = QStringLiteral("open_failed");
  }
  return out;
 }
 {
  QString normPath, walkPath, canonicalLeaf;
  QStringList walkParts;
  Home home;
  if (!normalizeWalkPath(directory, normPath, walkPath, walkParts, home) ||
      !verifyFdPath(dirFd.fd, walkPath, normPath, home, canonicalLeaf, true)) {
   out.state = QStringLiteral("unsafe");
   out.error = QStringLiteral("unsafe_directory");
   return out;
  }
 }
 out.directoryExists = true;

 qint64 presentBytes = 0;
 bool allVerified = verifyHashes;
 for (const auto& spec : pack.files) {
  const QByteArray encoded = QFile::encodeName(spec.fileName);
  // Sol S11: use O_NONBLOCK | O_NOFOLLOW so a FIFO or device planted in the
  // model folder can never block the resident during synchronous inspection.
  ScopedFd fileFd(::openat(dirFd.fd, encoded.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
  if (fileFd.fd < 0) {
   if (errno == ENOENT) {
    out.missingFiles.append(spec.fileName);
   } else {
    out.invalidFiles.append(spec.fileName);
   }
   allVerified = false;
   continue;
  }
  struct stat st{};
  if (::fstat(fileFd.fd, &st) != 0 || !S_ISREG(st.st_mode) || !ownedAndPrivate(st)) {
   out.invalidFiles.append(spec.fileName);
   allVerified = false;
   continue;
  }
  if (qint64(st.st_size) != spec.bytes) {
   out.invalidFiles.append(spec.fileName);
   allVerified = false;
   continue;
  }
  // Always record the stat stamp for size-matching regular files even when
  // SHA-256 verification fails so OcrModelService can retain negative
  // verification results until a file actually changes (Sol S6).
  FileStamp stamp;
  stamp.fileName = spec.fileName;
  stamp.dev = uint64_t(st.st_dev);
  stamp.ino = uint64_t(st.st_ino);
  stamp.size = qint64(st.st_size);
  stamp.mtimeSec = qint64(st.st_mtim.tv_sec);
  stamp.mtimeNsec = qint64(st.st_mtim.tv_nsec);
  stamp.ctimeSec = qint64(st.st_ctim.tv_sec);
  stamp.ctimeNsec = qint64(st.st_ctim.tv_nsec);
  out.stamps.append(stamp);
  if (verifyHashes) {
   QString actualHex;
   bool hashCancelled = false;
   if (!hashFileFd(fileFd.fd, spec.bytes, actualHex, isCancelled, &hashCancelled)) {
    if (hashCancelled) {
     out = Status{};
     out.totalBytes = pack.totalBytes();
     out.state = QStringLiteral("unsafe");
     out.error = QStringLiteral("cancelled");
     return out;
    }
    out.invalidFiles.append(spec.fileName);
    allVerified = false;
    continue;
   }
   if (actualHex != spec.sha256) {
    out.invalidFiles.append(spec.fileName);
    allVerified = false;
    continue;
   }
  }
  presentBytes += qint64(st.st_size);
 }

 out.bytes = presentBytes;
 if (out.missingFiles.isEmpty() && out.invalidFiles.isEmpty()) {
  out.state = QStringLiteral("installed");
  out.installed = true;
  out.verified = allVerified;
 } else if (out.invalidFiles.isEmpty() && out.missingFiles.size() == pack.files.size()) {
  out.state = QStringLiteral("missing");
  out.installed = false;
  out.verified = false;
 } else {
  out.state = QStringLiteral("corrupt");
  out.installed = false;
  out.verified = false;
  QByteArray ownerId;
  const bool retiredInstalled = pack.id == QLatin1String(paddleManifest::packId) &&
                                readOwnerSentinelId(dirFd.fd, ownerId) &&
                                isRetiredPackId(ownerId);
  out.error = retiredInstalled        ? QStringLiteral("outdated_pack")
              : !out.invalidFiles.isEmpty() ? QStringLiteral("integrity_mismatch")
                                            : QStringLiteral("incomplete_pack");
 }
 return out;
#endif
}

void cleanStaleStagingLocked(const ModelLock& lock, const Pack& pack) {
#ifndef Q_OS_LINUX
 Q_UNUSED(lock);
 Q_UNUSED(pack);
#else
 if (!lock.locked() || lock.parentFd() < 0) return;
 const int dupParent = ::dup(lock.parentFd());
 if (dupParent >= 0) {
  DIR* dir = ::fdopendir(dupParent);
  if (dir) {
   ::rewinddir(dir);
   QStringList staleDirs;
   while (struct dirent* entry = ::readdir(dir)) {
    const QString name = QFile::decodeName(entry->d_name);
    // Sol S4: only consider directories matching the exact generated 12-hex
    // naming format AND carrying a verified `.putgd-pack-owner` sentinel.
    if (validGeneratedStageName(name, stagingPrefix, lock.leafName()) ||
        validGeneratedStageName(name, previousPrefix, lock.leafName())) {
     staleDirs.append(name);
    }
   }
   ::closedir(dir);
   for (const auto& name : staleDirs) {
    (void)removeOwnedPackDirAt(lock.parentFd(), name, pack, true, true);
   }
  } else {
   ::close(dupParent);
  }
 }

 // Also clean any legacy `.putgd-stage-<12hex>` subdirectories inside `<leaf>`
 // that carry a verified `.putgd-pack-owner` sentinel (Sol S4).
 const QByteArray leafEncoded = QFile::encodeName(lock.leafName());
 ScopedFd leafFd(::openat(lock.parentFd(), leafEncoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
 if (leafFd.fd >= 0) {
  struct stat lst{};
  if (::fstat(leafFd.fd, &lst) == 0 && S_ISDIR(lst.st_mode) && ownedAndPrivate(lst)) {
   const int dupLeaf = ::dup(leafFd.fd);
   if (dupLeaf >= 0) {
    DIR* ldir = ::fdopendir(dupLeaf);
    if (ldir) {
     ::rewinddir(ldir);
     QStringList legacyStages;
     while (struct dirent* entry = ::readdir(ldir)) {
      const QString name = QFile::decodeName(entry->d_name);
      if (validGeneratedStageName(name, stagingPrefix, {})) legacyStages.append(name);
     }
     ::closedir(ldir);
     for (const auto& name : legacyStages) {
      (void)removeOwnedPackDirAt(leafFd.fd, name, pack, true, true);
     }
    } else {
     ::close(dupLeaf);
    }
   }
  }
 }
#endif
}

void removeSwappedPackDirLocked(const ModelLock& lock, const QString& swappedName, const Pack& pack) {
#ifndef Q_OS_LINUX
 Q_UNUSED(lock);
 Q_UNUSED(swappedName);
 Q_UNUSED(pack);
#else
 if (!lock.locked() || lock.parentFd() < 0) return;
 if (!validGeneratedStageName(swappedName, stagingPrefix, lock.leafName())) return;
 (void)removeOwnedPackDirAt(lock.parentFd(), swappedName, pack, false, false);
#endif
}

void cleanStaleStaging(const QString& directory, const Pack& pack) {
 ModelLock lock;
 Error ignored;
 bool missingParent = false;
 if (!lock.acquire(directory, false, ignored, &missingParent)) return;
 cleanStaleStagingLocked(lock, pack);
}

bool remove(const QString& directory, Error& error, bool* existed, const Pack& pack) {
 error = {};
 if (existed) *existed = false;
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 Q_UNUSED(pack);
 error = {QStringLiteral("ocr_model_unsupported"), QStringLiteral("PaddleOCR model removal is only available on Linux."), {}};
 return false;
#else
 ModelLock lock;
 bool missingParent = false;
 if (!lock.acquire(directory, false, error, &missingParent)) {
  if (missingParent) {
   error = {};
   return true; // already absent
  }
  return false;
 }
 // Clean any abandoned staging directories for this leaf under the exclusive lock.
 cleanStaleStagingLocked(lock, pack);

 const QByteArray leafEncoded = QFile::encodeName(lock.leafName());
 struct stat lst{};
 if (::fstatat(lock.parentFd(), leafEncoded.constData(), &lst, AT_SYMLINK_NOFOLLOW) != 0) {
  if (errno == ENOENT) return true;
  error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't inspect the PaddleOCR model folder."), {}};
  return false;
 }
 if (S_ISLNK(lst.st_mode) || !S_ISDIR(lst.st_mode)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("Refused to delete a symbolic link or non-directory at the model path."), {}};
  return false;
 }
 if (!ownedAndPrivate(lst)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("Refused to delete a model folder with unsafe ownership or permissions."), {}};
  return false;
 }
 // Sol S2: wait briefly for any active OCR reader to release its shared lock
 // before unlinking the installed model files.
 if (!lock.acquireReaderFence(error, 2000)) return false;
 QString unexpected;
 if (!removeOwnedPackDirAt(lock.parentFd(), lock.leafName(), pack, false, false, &unexpected)) {
  if (!unexpected.isEmpty()) {
   error = {QStringLiteral("ocr_model_unsafe"),
            QStringLiteral("Refused to delete the PaddleOCR model folder because it contains unexpected files (%1).").arg(unexpected),
            {{QStringLiteral("entry"), unexpected}}};
  } else {
   error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't delete all files in the PaddleOCR model folder."), {}};
  }
  return false;
 }
 if (existed) *existed = true;
 return true;
#endif
}

bool ortLibraryPresent(const QString& applicationDir) {
#ifndef Q_OS_LINUX
 Q_UNUSED(applicationDir);
 return false;
#else
 QStringList prefixes;
 const QString appDir = applicationDir.isEmpty() ? QCoreApplication::applicationDirPath() : applicationDir;
 if (!appDir.isEmpty()) {
  const QString prefix = QDir::cleanPath(appDir + QStringLiteral("/.."));
  if (!prefix.isEmpty() && prefix != QLatin1String("/")) prefixes.append(prefix);
 }
 // Bundled private / AppImage directories (matching OrtRuntime::defaultCandidates).
#ifdef PUTGD_INSTALL_LIBDIR
 const QString configuredLibdir = QString::fromUtf8(PUTGD_INSTALL_LIBDIR);
 if (!configuredLibdir.isEmpty() && QDir::isAbsolutePath(configuredLibdir)) {
  for (const auto& dir : {configuredLibdir + QStringLiteral("/putgd"), configuredLibdir}) {
   if (QFileInfo(dir + QStringLiteral("/libonnxruntime.so.1")).isFile() || hasVersionedOrtIn(dir)) return true;
  }
 }
#endif
 for (const auto& prefix : prefixes) {
  QStringList subs;
#ifdef PUTGD_INSTALL_LIBDIR
  if (!configuredLibdir.isEmpty() && !QDir::isAbsolutePath(configuredLibdir)) {
   subs << (configuredLibdir + QStringLiteral("/putgd")) << configuredLibdir;
  }
#endif
  subs << QStringLiteral("lib/x86_64-linux-gnu/putgd") << QStringLiteral("lib/putgd")
       << QStringLiteral("lib64/putgd") << QStringLiteral("lib") << QStringLiteral("lib64");
  for (const auto& sub : subs) {
   const QString dir = prefix + QLatin1Char('/') + sub;
   if (QFileInfo(dir + QStringLiteral("/libonnxruntime.so.1")).isFile() || hasVersionedOrtIn(dir)) return true;
  }
 }
 // System library directories only (matching TextJob's cleared child environment, Sol S8).
 for (const char* dir : {"/usr/lib/x86_64-linux-gnu", "/usr/lib64", "/usr/lib"}) {
  const QString qdir = QLatin1String(dir);
  if (QFileInfo(qdir + QStringLiteral("/libonnxruntime.so.1")).isFile() || hasVersionedOrtIn(qdir)) return true;
 }
 return false;
#endif
}

QString ortInstallHint() {
 return QStringLiteral("Install libonnxruntime1.21 (Debian), libonnxruntime1.23 (Ubuntu), onnxruntime (Fedora, Arch), or use the put.gd AppImage.");
}

} // namespace putgd::paddleModel
