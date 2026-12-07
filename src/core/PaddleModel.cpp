#include "PaddleModel.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#ifdef Q_OS_LINUX
#include <dirent.h>
#include <fcntl.h>
#include <pwd.h>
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

Home homeDirectory() {
 Home home;
 if (const auto* user = ::getpwuid(::getuid()); user && user->pw_dir && *user->pw_dir) {
  home.written = trimmedPath(QFile::decodeName(user->pw_dir));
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

bool verifyFdPath(int fd, const QString& walkPath, const QString& normPath, const Home& home, QString& canonicalPath) {
 struct stat st{};
 if (::fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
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

bool removeDirectoryContentsAt(int dirFd, int depth) {
 if (dirFd < 0 || depth > 4) return false;
 const int dupFd = ::fcntl(dirFd, F_DUPFD_CLOEXEC, 0);
 if (dupFd < 0) return false;
 DIR* dir = ::fdopendir(dupFd);
 if (!dir) {
  ::close(dupFd);
  return false;
 }
 bool ok = true;
 while (struct dirent* entry = ::readdir(dir)) {
  if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) continue;
  struct stat st{};
  if (::fstatat(dirFd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
   if (errno == ENOENT) continue;
   ok = false;
   continue;
  }
  if (S_ISDIR(st.st_mode)) {
   const int childFd = ::openat(dirFd, entry->d_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
   if (childFd < 0) {
    ok = false;
    continue;
   }
   const bool childOk = removeDirectoryContentsAt(childFd, depth + 1);
   ::close(childFd);
   if (!childOk || ::unlinkat(dirFd, entry->d_name, AT_REMOVEDIR) != 0) ok = false;
  } else {
   if (::unlinkat(dirFd, entry->d_name, 0) != 0 && errno != ENOENT) ok = false;
  }
 }
 ::closedir(dir);
 return ok;
}

bool hashRegularFd(int fd, qint64 expectedBytes, QString& outSha256) {
 outSha256.clear();
 QCryptographicHash hash(QCryptographicHash::Sha256);
 char buf[65536];
 qint64 total = 0;
 for (;;) {
  const ssize_t n = ::read(fd, buf, sizeof(buf));
  if (n < 0 && errno == EINTR) continue;
  if (n < 0) return false;
  if (n == 0) break;
  total += n;
  if (total > expectedBytes) return false;
  hash.addData(QByteArrayView(buf, qsizetype(n)));
 }
 if (total != expectedBytes) return false;
 outSha256 = QString::fromLatin1(hash.result().toHex());
 return true;
}

bool hasVersionedOrtIn(const QString& directory, int minMinor = 21) {
 const QDir dir(directory);
 if (!dir.exists()) return false;
 static const QRegularExpression pattern(QStringLiteral("^libonnxruntime\\.so\\.1\\.(\\d+)$"));
 for (const auto& name : dir.entryList({QStringLiteral("libonnxruntime.so.1.*")}, QDir::Files | QDir::Readable)) {
  const auto match = pattern.match(name);
  if (!match.hasMatch()) continue;
  bool ok = false;
  const int minor = match.captured(1).toInt(&ok);
  if (ok && minor >= minMinor) return true;
 }
 return false;
}
#endif

} // namespace

qint64 Pack::totalBytes() const {
 qint64 sum = 0;
 for (const auto& f : files) sum += f.bytes;
 return sum;
}

QJsonObject Pack::toJson() const {
 QJsonArray fileArray;
 for (const auto& f : files) {
  fileArray.append(QJsonObject{
      {QStringLiteral("fileName"), f.fileName},
      {QStringLiteral("bytes"), double(f.bytes)},
      {QStringLiteral("sha256"), f.sha256},
  });
 }
 return QJsonObject{
     {QStringLiteral("id"), id},
     {QStringLiteral("name"), name},
     {QStringLiteral("license"), license},
     {QStringLiteral("languages"), QJsonArray::fromStringList(languages)},
     {QStringLiteral("totalBytes"), double(totalBytes())},
     {QStringLiteral("files"), fileArray},
 };
}

QJsonObject Status::toJson() const {
 QJsonObject obj{
     {QStringLiteral("state"), state},
     {QStringLiteral("installed"), installed},
     {QStringLiteral("verified"), verified},
     {QStringLiteral("bytes"), double(bytes)},
     {QStringLiteral("totalBytes"), double(totalBytes)},
 };
 if (!missingFiles.isEmpty()) obj[QStringLiteral("missingFiles")] = QJsonArray::fromStringList(missingFiles);
 if (!invalidFiles.isEmpty()) obj[QStringLiteral("invalidFiles")] = QJsonArray::fromStringList(invalidFiles);
 if (!error.isEmpty()) obj[QStringLiteral("error")] = error;
 return obj;
}

const Pack& defaultPack() {
 // Official Apache-2.0 PaddlePaddle repositories pinned to immutable commit SHAs.
 // Standard .onnx format works across ONNX Runtime 1.21 (Debian 13) through 1.26+ (Fedora 45).
 static const Pack pack{
     QStringLiteral("ppocrv5-mobile-en"),
     QStringLiteral("PP-OCRv5 Mobile English"),
     QStringLiteral("Apache-2.0"),
     {QStringLiteral("eng")},
     {
         {
             QStringLiteral("det.onnx"),
             QStringLiteral("https://huggingface.co/PaddlePaddle/PP-OCRv5_mobile_det_onnx/resolve/e6f4fa85f00e168c862bc462aebca69eef9b3d3d/inference.onnx"),
             4826518,
             QStringLiteral("a431985659dc921974177a95adcfbb90fd9e51989a5e04d70d0b75f597b6e61d"),
         },
         {
             QStringLiteral("rec.onnx"),
             QStringLiteral("https://huggingface.co/PaddlePaddle/en_PP-OCRv5_mobile_rec_onnx/resolve/3fafbc3b5dcf93dd72add9f48368be8a3a2cd33b/inference.onnx"),
             7848423,
             QStringLiteral("b5f833dfc5d0eb71da397b4efa06ebeee9b431b690a47d6af40d77d8eabc557f"),
         },
         {
             QStringLiteral("ppocrv5_en_dict.txt"),
             QStringLiteral("https://raw.githubusercontent.com/PaddlePaddle/PaddleOCR/5cf92330404ea5860077b488557bdce2268e980e/ppocr/utils/dict/ppocrv5_en_dict.txt"),
             1416,
             QStringLiteral("e025a66d31f327ba0c232e03f407ae8d105e1e709e7ccb3f408aa778c24e70d6"),
         },
         {
             QStringLiteral("LICENSE"),
             QStringLiteral("https://raw.githubusercontent.com/PaddlePaddle/PaddleOCR/5cf92330404ea5860077b488557bdce2268e980e/LICENSE"),
             11376,
             QStringLiteral("3840c5c0c61c294264d2dd77b8777be6ddd90121ef4e0e64abcd22edea581d6e"),
         },
     },
 };
 return pack;
}

QString defaultDirectory() {
 const QString xdg = qEnvironmentVariable("XDG_DATA_HOME");
 const QString base = (!xdg.isEmpty() && QDir::isAbsolutePath(xdg))
                          ? QDir::cleanPath(xdg)
                          : QDir::cleanPath(QDir::homePath() + QStringLiteral("/.local/share"));
 return QDir::cleanPath(base + QStringLiteral("/putgd/models/paddleocr"));
}

int openSafeDirectory(const QString& directory, QString& canonicalPath, bool* missing, QString* reason) {
 canonicalPath.clear();
 if (missing) *missing = false;
 if (reason) reason->clear();
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 if (reason) *reason = QStringLiteral("unsupported_platform");
 return -1;
#else
 QString normPath, walkPath;
 QStringList walkParts;
 Home home;
 if (!normalizeWalkPath(directory, normPath, walkPath, walkParts, home)) {
  if (reason) *reason = QStringLiteral("invalid_path");
  return -1;
 }
 ScopedFd fd(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
 if (fd.fd < 0) {
  if (reason) *reason = QStringLiteral("open_root_failed");
  return -1;
 }
 for (const auto& part : walkParts) {
  const QByteArray encoded = QFile::encodeName(part);
  if (encoded.isEmpty() || encoded.contains('/')) {
   if (reason) *reason = QStringLiteral("invalid_path");
   return -1;
  }
  const int next = ::openat(fd.fd, encoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (next < 0) {
   if (errno == ENOENT) {
    if (missing) *missing = true;
    if (reason) *reason = QStringLiteral("missing");
   } else if (errno == ELOOP || errno == ENOTDIR) {
    if (reason) *reason = QStringLiteral("symlink_or_not_dir");
   } else {
    if (reason) *reason = QStringLiteral("open_failed");
   }
   return -1;
  }
  fd.reset(next);
 }
 if (!verifyFdPath(fd.fd, walkPath, normPath, home, canonicalPath)) {
  if (reason) *reason = QStringLiteral("unsafe_path");
  return -1;
 }
 return fd.release();
#endif
}

int ensureSafeDirectory(const QString& directory, QString& canonicalPath, Error& error) {
 canonicalPath.clear();
 error = {};
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 error = {QStringLiteral("ocr_model_unsupported"), QStringLiteral("PaddleOCR models are only supported on Linux."), {}};
 return -1;
#else
 QString normPath, walkPath;
 QStringList walkParts;
 Home home;
 if (!normalizeWalkPath(directory, normPath, walkPath, walkParts, home)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The model folder path is not valid or points to an unsafe location."), {}};
  return -1;
 }
 ScopedFd fd(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
 if (fd.fd < 0) {
  error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't open the filesystem root for the model folder."), {}};
  return -1;
 }
 for (const auto& part : walkParts) {
  const QByteArray encoded = QFile::encodeName(part);
  if (encoded.isEmpty() || encoded.contains('/')) {
   error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The model folder path is not valid."), {}};
   return -1;
  }
  int next = ::openat(fd.fd, encoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (next < 0 && errno == ENOENT) {
   if (::mkdirat(fd.fd, encoded.constData(), 0700) != 0 && errno != EEXIST) {
    error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't create the PaddleOCR model folder."), {}};
    return -1;
   }
   next = ::openat(fd.fd, encoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  }
  if (next < 0) {
   if (errno == ELOOP || errno == ENOTDIR) {
    error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model folder path contains a symbolic link or non-directory, which is refused for safety."), {}};
   } else {
    error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't open the PaddleOCR model folder."), {}};
   }
   return -1;
  }
  fd.reset(next);
 }
 if (!verifyFdPath(fd.fd, walkPath, normPath, home, canonicalPath)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model folder path failed safety checks."), {}};
  return -1;
 }
 return fd.release();
#endif
}

Status inspect(const QString& directory, bool verifyHashes, const Pack& pack) {
 Status status;
 status.totalBytes = pack.totalBytes();
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 Q_UNUSED(verifyHashes);
 status.state = QStringLiteral("unsafe");
 status.error = QStringLiteral("unsupported_platform");
 return status;
#else
 QString canonical, reason;
 bool missing = false;
 ScopedFd dirFd(openSafeDirectory(directory, canonical, &missing, &reason));
 if (dirFd.fd < 0) {
  if (missing) {
   status.state = QStringLiteral("missing");
   for (const auto& f : pack.files) status.missingFiles.append(f.fileName);
  } else {
   status.state = QStringLiteral("unsafe");
   status.error = reason.isEmpty() ? QStringLiteral("unsafe_path") : reason;
  }
  return status;
 }

 bool anyPresent = false;
 bool allValid = true;
 for (const auto& spec : pack.files) {
  const QByteArray name = QFile::encodeName(spec.fileName);
  struct stat lst{};
  if (::fstatat(dirFd.fd, name.constData(), &lst, AT_SYMLINK_NOFOLLOW) != 0) {
   status.missingFiles.append(spec.fileName);
   allValid = false;
   continue;
  }
  anyPresent = true;
  if (S_ISLNK(lst.st_mode) || !S_ISREG(lst.st_mode)) {
   status.invalidFiles.append(spec.fileName);
   allValid = false;
   continue;
  }
  ScopedFd fileFd(::openat(dirFd.fd, name.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if (fileFd.fd < 0) {
   status.invalidFiles.append(spec.fileName);
   allValid = false;
   continue;
  }
  struct stat st{};
  if (::fstat(fileFd.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size != spec.bytes) {
   status.invalidFiles.append(spec.fileName);
   allValid = false;
   continue;
  }
  if (verifyHashes) {
   QString actualSha;
   if (!hashRegularFd(fileFd.fd, spec.bytes, actualSha) || actualSha != spec.sha256) {
    status.invalidFiles.append(spec.fileName);
    allValid = false;
    continue;
   }
  }
  status.bytes += st.st_size;
 }

 if (allValid) {
  status.state = QStringLiteral("installed");
  status.installed = true;
  status.verified = verifyHashes;
 } else if (!anyPresent) {
  status.state = QStringLiteral("missing");
 } else {
  status.state = QStringLiteral("corrupt");
  status.error = !status.invalidFiles.isEmpty() ? QStringLiteral("verification_failed") : QStringLiteral("incomplete");
 }
 return status;
#endif
}

void cleanStaleStaging(const QString& directory) {
#ifdef Q_OS_LINUX
 QString canonical;
 ScopedFd dirFd(openSafeDirectory(directory, canonical));
 if (dirFd.fd < 0) return;
 const int dupFd = ::fcntl(dirFd.fd, F_DUPFD_CLOEXEC, 0);
 if (dupFd < 0) return;
 DIR* dir = ::fdopendir(dupFd);
 if (!dir) {
  ::close(dupFd);
  return;
 }
 while (struct dirent* entry = ::readdir(dir)) {
  const char* name = entry->d_name;
  if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) continue;
  const bool isStageDir = std::strncmp(name, stagingPrefix, std::strlen(stagingPrefix)) == 0;
  const size_t len = std::strlen(name);
  const bool isPart = len > 5 && std::strcmp(name + len - 5, ".part") == 0;
  if (!isStageDir && !isPart) continue;
  struct stat st{};
  if (::fstatat(dirFd.fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
  if (S_ISDIR(st.st_mode) && isStageDir) {
   ScopedFd stageFd(::openat(dirFd.fd, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
   if (stageFd.fd >= 0) {
    removeDirectoryContentsAt(stageFd.fd, 0);
    stageFd.reset();
    ::unlinkat(dirFd.fd, name, AT_REMOVEDIR);
   }
  } else if (S_ISREG(st.st_mode) && isPart) {
   ::unlinkat(dirFd.fd, name, 0);
  }
 }
 ::closedir(dir);
#else
 Q_UNUSED(directory);
#endif
}

bool remove(const QString& directory, Error& error, bool* existed) {
 error = {};
 if (existed) *existed = false;
#ifndef Q_OS_LINUX
 Q_UNUSED(directory);
 error = {QStringLiteral("ocr_model_unsupported"), QStringLiteral("PaddleOCR models are only supported on Linux."), {}};
 return false;
#else
 QString normPath, walkPath;
 QStringList walkParts;
 Home home;
 if (!normalizeWalkPath(directory, normPath, walkPath, walkParts, home) || walkParts.size() < 2) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The PaddleOCR model folder path is not valid."), {}};
  return false;
 }
 const QString leaf = walkParts.takeLast();
 ScopedFd parentFd(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
 if (parentFd.fd < 0) {
  error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't open the filesystem root."), {}};
  return false;
 }
 for (const auto& part : walkParts) {
  const QByteArray encoded = QFile::encodeName(part);
  const int next = ::openat(parentFd.fd, encoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (next < 0) {
   if (errno == ENOENT) return true; // already absent
   if (errno == ELOOP || errno == ENOTDIR) {
    error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("Refused to delete through a symbolic link."), {}};
   } else {
    error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't access the PaddleOCR model folder."), {}};
   }
   return false;
  }
  parentFd.reset(next);
 }
 const QByteArray leafEncoded = QFile::encodeName(leaf);
 struct stat lst{};
 if (::fstatat(parentFd.fd, leafEncoded.constData(), &lst, AT_SYMLINK_NOFOLLOW) != 0) {
  if (errno == ENOENT) return true;
  error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't inspect the PaddleOCR model folder."), {}};
  return false;
 }
 if (S_ISLNK(lst.st_mode) || !S_ISDIR(lst.st_mode)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("Refused to delete a symbolic link or non-directory at the model path."), {}};
  return false;
 }
 ScopedFd leafFd(::openat(parentFd.fd, leafEncoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
 if (leafFd.fd < 0) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("Refused to delete through a symbolic link."), {}};
  return false;
 }
 QString canonical;
 if (!verifyFdPath(leafFd.fd, walkPath, normPath, home, canonical)) {
  error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("The model folder failed safety checks."), {}};
  return false;
 }
 if (existed) *existed = true;
 const bool cleared = removeDirectoryContentsAt(leafFd.fd, 0);
 leafFd.reset();
 if (!cleared || (::unlinkat(parentFd.fd, leafEncoded.constData(), AT_REMOVEDIR) != 0 && errno != ENOENT)) {
  error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't delete all files in the PaddleOCR model folder."), {}};
  return false;
 }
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
 for (const auto& prefix : prefixes) {
  QStringList subs;
#ifdef PUTGD_INSTALL_LIBDIR
  const QString libdir = QString::fromUtf8(PUTGD_INSTALL_LIBDIR);
  if (!libdir.isEmpty()) {
   subs << (libdir + QStringLiteral("/putgd")) << libdir;
  }
#endif
  subs << QStringLiteral("lib/x86_64-linux-gnu/putgd") << QStringLiteral("lib/putgd")
       << QStringLiteral("lib64/putgd") << QStringLiteral("lib") << QStringLiteral("lib64");
  for (const auto& sub : subs) {
   const QString dir = prefix + QLatin1Char('/') + sub;
   if (QFileInfo(dir + QStringLiteral("/libonnxruntime.so.1")).isFile() || hasVersionedOrtIn(dir)) return true;
  }
 }
 // LD_LIBRARY_PATH entries.
 for (const auto& entry : qEnvironmentVariable("LD_LIBRARY_PATH").split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
  if (QFileInfo(entry + QStringLiteral("/libonnxruntime.so.1")).isFile() || hasVersionedOrtIn(entry)) return true;
 }
 // System library directories (Debian 13, Ubuntu 26.04, Fedora, Arch).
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
