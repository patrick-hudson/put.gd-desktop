#include "OrtLoader.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <climits>
#include <cstdlib>
#include <dlfcn.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include "putgd/strings/core.h"

namespace putgd::ocr {
namespace {

QString resolvedPath(const QString& path) {
 char buffer[PATH_MAX + 1]{};
 if (!::realpath(QFile::encodeName(path).constData(), buffer)) return {};
 return QFile::decodeName(buffer);
}

QString currentExecutablePrefix() {
 char buffer[PATH_MAX + 1]{};
 const auto n = ::readlink("/proc/self/exe", buffer, PATH_MAX);
 if (n <= 0) return {};
 QString path = QFile::decodeName(QByteArray(buffer, int(n)));
 for (int i = 0; i < 2; ++i) {
  const auto slash = path.lastIndexOf(QLatin1Char('/'));
  if (slash <= 0) return {};
  path.truncate(slash);
 }
 return path;
}

bool staysUnderPrefix(const QString& candidate, const QString& realPrefix) {
 const QString realCandidate = resolvedPath(candidate);
 if (realCandidate.isEmpty() || realPrefix.isEmpty()) return false;
 const QString bound = realPrefix.endsWith(QLatin1Char('/')) ? realPrefix : realPrefix + QLatin1Char('/');
 return realCandidate.startsWith(bound);
}

QString loadedPathForSymbol(const void* symbol, const QString& fallback) {
 Dl_info info{};
 if (symbol && ::dladdr(symbol, &info) != 0 && info.dli_fname && *info.dli_fname) {
  return QFile::decodeName(info.dli_fname);
 }
 return fallback;
}

} // namespace

OrtRuntime::~OrtRuntime() {
 if (handle_ && !keepLoaded_) {
  ::dlclose(handle_);
 }
}

OrtRuntime::OrtRuntime(OrtRuntime&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)),
      api_(std::exchange(other.api_, nullptr)),
      version_(std::move(other.version_)),
      libraryPath_(std::move(other.libraryPath_)),
      error_(std::move(other.error_)),
      keepLoaded_(std::exchange(other.keepLoaded_, false)) {}

OrtRuntime& OrtRuntime::operator=(OrtRuntime&& other) noexcept {
 if (this != &other) {
  if (handle_ && !keepLoaded_) ::dlclose(handle_);
  handle_ = std::exchange(other.handle_, nullptr);
  api_ = std::exchange(other.api_, nullptr);
  version_ = std::move(other.version_);
  libraryPath_ = std::move(other.libraryPath_);
  error_ = std::move(other.error_);
  keepLoaded_ = std::exchange(other.keepLoaded_, false);
 }
 return *this;
}

const OrtRuntime& OrtRuntime::shared() {
 static const OrtRuntime instance = [] {
  OrtRuntime rt = OrtRuntime::load();
  rt.keepLoaded_ = true;
  return rt;
 }();
 return instance;
}

QStringList OrtRuntime::versionedCandidatesIn(const QString& directory, int minimumMinor) {
 QDir dir(directory);
 if (!dir.exists()) return {};
 // Matches distro SONAMEs such as Debian 13's libonnxruntime.so.1.21 and
 // Ubuntu 26.04's libonnxruntime.so.1.23 (ignoring patch-level files or
 // older incompatible ABI minors).
 static const QRegularExpression re(QStringLiteral("^libonnxruntime\\.so\\.1\\.([0-9]+)$"));
 struct Entry {
  int minor = 0;
  QString path;
 };
 std::vector<Entry> found;
 const auto entries = dir.entryList({QStringLiteral("libonnxruntime.so.1.*")},
                                    QDir::Files | QDir::System | QDir::Readable);
 for (const auto& name : entries) {
  const auto match = re.match(name);
  if (!match.hasMatch()) continue;
  bool ok = false;
  const int minor = match.captured(1).toInt(&ok);
  if (!ok || minor < minimumMinor) continue;
  found.push_back({minor, dir.filePath(name)});
 }
 std::sort(found.begin(), found.end(), [](const Entry& a, const Entry& b) {
  if (a.minor != b.minor) return a.minor > b.minor;
  return a.path < b.path;
 });
 QStringList out;
 out.reserve(qsizetype(found.size()));
 for (const auto& entry : found) out.append(entry.path);
 return out;
}

QStringList OrtRuntime::defaultCandidates(const QString& executablePrefix) {
 QStringList candidates;
 const auto appendUnique = [&](const QString& item) {
  if (!item.isEmpty() && !candidates.contains(item)) candidates.append(item);
 };

 // 1. Private / AppImage copies under the helper's resolved installation prefix.
 // Rejects symlinks that escape the prefix tree. Prefer the configured
 // installation library directory (e.g. lib/x86_64-linux-gnu on Debian/Ubuntu,
 // lib64 on Fedora, lib on Arch/AppImage) before standard fallbacks.
 const QString prefix = executablePrefix.isEmpty() ? currentExecutablePrefix() : executablePrefix;
 const QString realPrefix = resolvedPath(prefix);
 QStringList relativeLocations;
#ifdef PUTGD_INSTALL_LIBDIR
 {
  QString libdir = QStringLiteral(PUTGD_INSTALL_LIBDIR);
  while (libdir.endsWith(QLatin1Char('/'))) libdir.chop(1);
  if (!libdir.isEmpty()) {
   if (libdir.startsWith(QLatin1Char('/'))) {
    if (executablePrefix.isEmpty()) {
     for (const auto& abs : {libdir + QStringLiteral("/putgd/libonnxruntime.so.1"),
                             libdir + QStringLiteral("/libonnxruntime.so.1")}) {
      if (QFileInfo::exists(abs)) appendUnique(abs);
     }
    }
   } else {
    relativeLocations.append(libdir + QStringLiteral("/putgd/libonnxruntime.so.1"));
    relativeLocations.append(libdir + QStringLiteral("/libonnxruntime.so.1"));
   }
  }
 }
#endif
 for (const char* rel : {"lib/x86_64-linux-gnu/putgd/libonnxruntime.so.1",
                         "lib/putgd/libonnxruntime.so.1",
                         "lib64/putgd/libonnxruntime.so.1",
                         "lib/x86_64-linux-gnu/libonnxruntime.so.1",
                         "lib/libonnxruntime.so.1",
                         "lib64/libonnxruntime.so.1"}) {
  const QString relStr = QLatin1String(rel);
  if (!relativeLocations.contains(relStr)) relativeLocations.append(relStr);
 }
 if (!realPrefix.isEmpty()) {
  for (const QString& rel : relativeLocations) {
   const QString candidate = realPrefix + QLatin1Char('/') + rel;
   if (QFileInfo::exists(candidate) && staysUnderPrefix(candidate, realPrefix)) {
    appendUnique(candidate);
   }
  }
 }

 // 2. Standard system SONAME (Fedora, Arch, or explicit LD_LIBRARY_PATH).
 appendUnique(QStringLiteral("libonnxruntime.so.1"));

 // 3. Versioned distro SONAMEs (Debian 13: .1.21, Ubuntu 26.04: .1.23) sorted
 // highest minor first across standard x86_64 library directories.
 struct Versioned {
  int minor = 0;
  QString path;
 };
 std::vector<Versioned> versioned;
 static const QRegularExpression minorRe(QStringLiteral("libonnxruntime\\.so\\.1\\.([0-9]+)$"));
 for (const char* dir : {"/usr/lib/x86_64-linux-gnu", "/usr/lib64", "/usr/lib"}) {
  for (const auto& path : versionedCandidatesIn(QLatin1String(dir), int(kOrtApiVersion))) {
   const auto m = minorRe.match(path);
   if (!m.hasMatch()) continue;
   versioned.push_back({m.captured(1).toInt(), path});
  }
 }
 std::stable_sort(versioned.begin(), versioned.end(), [](const Versioned& a, const Versioned& b) {
  return a.minor > b.minor;
 });
 for (const auto& v : versioned) appendUnique(v.path);

 return candidates;
}

OrtRuntime OrtRuntime::load(const QStringList& explicitCandidates) {
 OrtRuntime result;
 const QStringList candidates = explicitCandidates.isEmpty() ? defaultCandidates() : explicitCandidates;
 if (candidates.isEmpty()) {
  result.error_ = QStringLiteral("onnxruntime_not_found");
  return result;
 }

 QString lastFailure;
 for (const auto& candidate : candidates) {
  const QByteArray encoded = QFile::encodeName(candidate);
  if (encoded.isEmpty()) continue;

  ::dlerror(); // clear stale error
  void* handle = ::dlopen(encoded.constData(), RTLD_NOW | RTLD_LOCAL);
  if (!handle) {
   const char* err = ::dlerror();
   lastFailure = err ? putgd::strings::core::ort_loader::candidate_error(candidate, QString::fromLocal8Bit(err)) : putgd::strings::core::ort_loader::candidate_dlopen_failed(candidate);
   continue;
  }

  using GetApiBaseFn = const OrtApiBase* (*)(void);
  ::dlerror();
  auto* sym = ::dlsym(handle, "OrtGetApiBase");
  if (!sym) {
   ::dlclose(handle);
   lastFailure = putgd::strings::core::ort_loader::candidate_missing_ortgetapibase(candidate);
   continue;
  }

  const auto getApiBase = reinterpret_cast<GetApiBaseFn>(sym);
  const OrtApiBase* base = getApiBase();
  if (!base || !base->GetApi) {
   ::dlclose(handle);
   lastFailure = putgd::strings::core::ort_loader::candidate_invalid_ortapibase(candidate);
   continue;
  }

  const OrtApi* api = base->GetApi(kOrtApiVersion);
  if (!api) {
   const QString ver = (base->GetVersionString && base->GetVersionString())
                           ? QString::fromUtf8(base->GetVersionString())
                           : QStringLiteral("unknown");
   ::dlclose(handle);
   lastFailure = putgd::strings::core::ort_loader::candidate_onnx_runtime_ver_does_not(candidate, ver, QString::number(kOrtApiVersion));
   continue;
  }

  result.handle_ = handle;
  result.api_ = api;
  result.version_ = (base->GetVersionString && base->GetVersionString())
                        ? QString::fromUtf8(base->GetVersionString())
                        : QString();
  result.libraryPath_ = loadedPathForSymbol(sym, candidate);
  // Keep a valid ONNX Runtime library mapped for process lifetime so reloading
  // never triggers duplicate protobuf descriptor registration.
  result.keepLoaded_ = true;
  return result;
 }

 result.error_ = lastFailure.isEmpty() ? QStringLiteral("onnxruntime_not_found") : lastFailure;
 return result;
}

} // namespace putgd::ocr
