#pragma once
#include "ort/onnxruntime_c_api.h"
#include <QString>
#include <QStringList>
#include <cstdint>

// Lazy, CPU-only dlopen loader for the ONNX Runtime C API (#2364).
// putgd-ocr never links libonnxruntime at build time: Tesseract jobs never touch
// or map it, and PaddleOCR probes private/AppImage copies before system SONAMEs.
namespace putgd::ocr {

// Minimum ONNX Runtime C API version required (Debian 13 ships 1.21; Ubuntu 26.04
// ships 1.23; Fedora 44/45 and Arch ship >= 1.22). All >= 1.21 libraries serve
// GetApi(21) with stable forward-compatible ABI.
inline constexpr uint32_t kOrtApiVersion = 21;

class OrtRuntime final {
public:
 OrtRuntime() = default;
 ~OrtRuntime();
 OrtRuntime(const OrtRuntime&) = delete;
 OrtRuntime& operator=(const OrtRuntime&) = delete;
 OrtRuntime(OrtRuntime&& other) noexcept;
 OrtRuntime& operator=(OrtRuntime&& other) noexcept;

 // Process-wide lazy singleton: loads once on first call, never dlcloses a
 // valid ONNX Runtime library (avoids duplicate protobuf registration or C++
 // TLS teardown hazards on reload). Zero cost when never called.
 static const OrtRuntime& shared();

 // Probes the given candidate paths/SONAMEs in order (defaults to
 // defaultCandidates() when empty). On failure, available() is false and
 // error() describes why no compatible runtime could be loaded.
 static OrtRuntime load(const QStringList& candidates = {});

 // Ordered library paths/SONAMEs probed by default:
 //  1. Bundled private/AppImage copies under the helper's resolved install prefix
 //     (<prefix>/lib/putgd/libonnxruntime.so.1, <prefix>/lib/libonnxruntime.so.1, ...)
 //  2. Standard system SONAME (libonnxruntime.so.1: Fedora, Arch, LD_LIBRARY_PATH)
 //  3. Versioned distro SONAMEs (libonnxruntime.so.1.<minor>, minor >= 21, highest first)
 //     in /usr/lib/x86_64-linux-gnu, /usr/lib64, /usr/lib (Debian 13, Ubuntu 26.04).
 static QStringList defaultCandidates(const QString& executablePrefix = {});

 // Scans one directory for versioned libonnxruntime.so.1.<minor> entries with
 // minor >= minimumMinor, sorted highest minor first.
 static QStringList versionedCandidatesIn(const QString& directory, int minimumMinor = int(kOrtApiVersion));

 bool available() const { return api_ != nullptr; }
 const OrtApi* api() const { return api_; }
 QString version() const { return version_; }
 QString libraryPath() const { return libraryPath_; }
 QString error() const { return error_; }

private:
 void* handle_ = nullptr;
 const OrtApi* api_ = nullptr;
 QString version_;
 QString libraryPath_;
 QString error_;
 bool keepLoaded_ = false;
};

} // namespace putgd::ocr
