#pragma once
#include "Error.h"
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

// Pinned PP-OCRv5 Mobile English model pack metadata, path safety, integrity
// inspection and removal (#2364). Qt Core only: linked by putgd_core so the
// resident, putgd-ui and putgd-cli share one contract without linking QtNetwork,
// OpenSSL or ONNX Runtime into the resident or UI.
namespace putgd::paddleModel {

struct FileSpec {
 QString fileName; // basename inside the model directory (no slashes)
 QString url;      // commit-immutable upstream HTTPS URL
 qint64 bytes = 0; // exact expected byte count
 QString sha256;   // lowercase 64-hex SHA-256
};

struct Pack {
 QString id;
 QString name;
 QString license;
 QStringList languages;
 QList<FileSpec> files;
 qint64 totalBytes() const;
 QJsonObject toJson() const;
};

struct Status {
 // "missing" | "installed" | "corrupt" | "unsafe"
 QString state = QStringLiteral("missing");
 bool installed = false;
 bool verified = false;
 qint64 bytes = 0;
 qint64 totalBytes = 0;
 QStringList missingFiles;
 QStringList invalidFiles;
 QString error;
 QJsonObject toJson() const;
};

inline constexpr char stagingPrefix[] = ".putgd-stage-";

// The hardcoded, Apache-2.0, commit-immutable PP-OCRv5 Mobile EN pack.
const Pack& defaultPack();

// Default user-writable model directory:
// $XDG_DATA_HOME/putgd/models/paddleocr when XDG_DATA_HOME is an absolute path,
// otherwise $HOME/.local/share/putgd/models/paddleocr.
QString defaultDirectory();

// Open an existing model directory safely by walking each path component with
// O_DIRECTORY|O_NOFOLLOW (preserving Atomic Linux's home-directory alias while
// rejecting symlinks elsewhere, "/" and the user's home directory). Returns an
// owned fd >= 0 on success, or -1 on error (setting `missing` when the leaf or
// an intermediate directory simply does not exist yet vs unsafe/symlink).
int openSafeDirectory(const QString& directory, QString& canonicalPath, bool* missing = nullptr, QString* reason = nullptr);

// Ensure the model directory exists without following any symlink below home,
// creating missing directories with mode 0700, and return an owned fd >= 0.
int ensureSafeDirectory(const QString& directory, QString& canonicalPath, Error& error);

// Inspect the installed files against `pack` (defaulting to defaultPack()).
// When `verifyHashes` is false, checks regular-file type, O_NOFOLLOW, and exact
// byte sizes; when true, also verifies every file's exact SHA-256 digest.
Status inspect(const QString& directory, bool verifyHashes = false, const Pack& pack = defaultPack());

// Remove any stale `.putgd-stage-*` subdirectories or `.part` files left inside
// `directory` by an interrupted download, without following symlinks.
void cleanStaleStaging(const QString& directory);

// Safely delete the installed model directory (and any staging/files inside it)
// without following symlinks. Returns true if removed or already absent.
bool remove(const QString& directory, Error& error, bool* existed = nullptr);

// Fast, non-spawning filesystem probe for a compatible ONNX Runtime library
// (matching OrtRuntime::defaultCandidates without dlopen or spawning a child).
// Used as a fallback before OcrModelService's async `putgd-ocr --ort-probe`
// finishes, or when OcrModelService is not attached.
bool ortLibraryPresent(const QString& applicationDir = {});

// Plain-English distro installation guidance when libonnxruntime is missing.
QString ortInstallHint();

} // namespace putgd::paddleModel
