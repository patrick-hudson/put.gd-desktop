#pragma once
#include "Error.h"
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>

// Pinned PP-OCRv6 Tiny model pack metadata, path safety, cross-process
// locking, integrity inspection and ownership-checked removal (#2364). Qt Core
// only: linked by putgd_core so the resident, putgd-ui and putgd-cli share one
// contract without linking QtNetwork, OpenSSL or ONNX Runtime into the resident
// or UI.
namespace putgd::paddleModel {

struct FileSpec {
 QString fileName; // basename inside the model directory (no slashes)
 QString url;      // commit-immutable upstream HTTPS URL
 qint64 bytes = 0; // exact expected byte count
 QString sha256;   // lowercase 64-hex SHA-256
};

struct FileStamp {
 QString fileName;
 uint64_t dev = 0;
 uint64_t ino = 0;
 qint64 size = 0;
 qint64 mtimeSec = 0;
 qint64 mtimeNsec = 0;
 qint64 ctimeSec = 0;
 qint64 ctimeNsec = 0;
 bool operator==(const FileStamp& other) const = default;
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
 bool directoryExists = false;
 qint64 bytes = 0;
 qint64 totalBytes = 0;
 QStringList missingFiles;
 QStringList invalidFiles;
 QList<FileStamp> stamps;
 QString error;
 QJsonObject toJson() const;
};

// Cross-process exclusive non-blocking flock guard on `<parent>/.putgd-mut-<leaf>.lock`
// (Sol S3). Coordinates concurrent CLI downloads, resident startup cleanup, and
// model deletion across independent processes.
class ModelLock final {
public:
 ModelLock() = default;
 ~ModelLock();
 ModelLock(const ModelLock&) = delete;
 ModelLock& operator=(const ModelLock&) = delete;
 ModelLock(ModelLock&& other) noexcept;
 ModelLock& operator=(ModelLock&& other) noexcept;

 // Acquire an exclusive lock for `directory`. When `createParent` is true,
 // ensures the parent directory exists safely before opening the lock file.
 // On contention sets error.code = "ocr_model_busy"; on unsafe path/ownership
 // sets error.code = "ocr_model_unsafe". When `createParent` is false and the
 // parent does not exist yet, returns false with empty error (`missingParent=true`).
 bool acquire(const QString& directory, bool createParent, Error& error, bool* missingParent = nullptr);
 // Acquire an exclusive reader fence (`LOCK_EX` on `<parent>/.putgd-rd-<leaf>.lock`)
 // while holding the mutation lock so concurrent OCR helper readers (`LOCK_SH`)
 // finish loading their open directory before atomic pack swap or deletion
 // unlinks previous files (Sol S2). Waits up to `timeoutMs` (polling `isCancelled`
 // when provided) before failing with `ocr_model_busy` or `cancelled`.
 bool acquireReaderFence(Error& error,
                         int timeoutMs = 15000,
                         const std::function<bool()>& isCancelled = {},
                         const std::function<void()>& onContended = {});
 void releaseReaderFence();
 void release();
 bool locked() const { return lockFd_ >= 0; }
 int parentFd() const { return parentFd_; }
 QString canonicalParent() const { return canonicalParent_; }
 QString leafName() const { return leafName_; }

private:
 int parentFd_ = -1;
 int lockFd_ = -1;
 int readLockFd_ = -1;
 QString canonicalParent_;
 QString leafName_;
};

inline constexpr char stagingPrefix[] = ".putgd-stage-";
inline constexpr char previousPrefix[] = ".putgd-prev-";
inline constexpr char ownerSentinel[] = ".putgd-pack-owner";

// The hardcoded, Apache-2.0, commit-immutable PP-OCRv6 Tiny pack.
const Pack& defaultPack();

// Default user-writable model directory:
// $XDG_DATA_HOME/putgd/models/paddleocr when XDG_DATA_HOME is an absolute path,
// otherwise $HOME/.local/share/putgd/models/paddleocr.
QString defaultDirectory();
// A model directory as messages name it, never as a resolved path (recognition errors carry no user-specific
// paths, docs/user/errors.md): "~/.local/share/putgd/models/paddleocr" for the default folder,
// "$XDG_DATA_HOME/putgd/models/paddleocr" when XDG_DATA_HOME moves it, and "the PaddleOCR model folder" for any
// other folder.
QString displayDirectory(const QString& directory = defaultDirectory());

// Check whether a stat's uid/gid/mode belongs to the effective user without
// unsafe world-write or shared-group-write permissions (permitting standard
// Linux User Private Groups where gid matches the user's sole private group).
bool isOwnedAndPrivate(unsigned int uid, unsigned int gid, unsigned int mode);

// Split a requested model directory into a safe parent path and leaf name,
// rejecting "/", home directory, relative paths, "." and "..".
bool splitParentAndLeaf(const QString& directory, QString& parentDir, QString& leafName, QString* reason = nullptr);

// Open an existing model directory safely by walking each path component with
// O_DIRECTORY|O_NOFOLLOW (preserving Atomic Linux's home-directory alias while
// rejecting symlinks elsewhere, "/" and the user's home directory, and checking
// directory ownership and non-group/world-writable permissions). Returns an
// owned fd >= 0 on success, or -1 on error.
int openSafeDirectory(const QString& directory, QString& canonicalPath, bool* missing = nullptr, QString* reason = nullptr);

// Ensure `directory` exists without following any symlink below home, creating
// missing directories with mode 0700 and verifying ownership/permissions.
int ensureSafeDirectory(const QString& directory, QString& canonicalPath, Error& error);

// Check that an opened directory contains only manifest-owned files and
// `.putgd-pack-owner` (never arbitrary user files or subdirectories).
bool directoryHasOnlyPackFiles(int dirFd, const Pack& pack, QString* unexpected = nullptr);

// Inspect the installed files against `pack` (defaulting to defaultPack()).
// When `verifyHashes` is false, checks regular-file type, O_NOFOLLOW, ownership,
// exact byte sizes and records stat stamps; when true, also verifies every
// file's exact SHA-256 digest. Both modes acquire a bounded, cancellation-aware
// shared reader fence before inspecting an existing pack (Sol R6 #1).
Status inspect(const QString& directory,
               bool verifyHashes = false,
               const Pack& pack = defaultPack(),
               const std::function<bool()>& isCancelled = {},
               int lockTimeoutMs = -1,
               const std::function<void()>& onLockContended = {});

// Remove any stale put.gd-owned staging directories left by an interrupted
// download, ONLY while holding an exclusive cross-process ModelLock (Sol S3/S4).
// Never deletes arbitrary user files or `.part` files outside put.gd staging dirs.
void cleanStaleStaging(const QString& directory, const Pack& pack = defaultPack());

// Internal variant when caller already holds an active ModelLock.
void cleanStaleStagingLocked(const ModelLock& lock, const Pack& pack = defaultPack());

// Remove a directory just atomically exchanged out of `<leaf>` during pack
// replacement (Sol S2), verifying the generated staging name, ownership, and
// pack-only contents without requiring a pre-existing owner sentinel.
void removeSwappedPackDirLocked(const ModelLock& lock, const QString& swappedName, const Pack& pack = defaultPack());

// Safely delete the installed model directory (only manifest-owned files +
// owner sentinel) while holding an exclusive ModelLock, refusing if any
// unexpected user files exist or ownership is unsafe (Sol S3/S4).
bool remove(const QString& directory, Error& error, bool* existed = nullptr, const Pack& pack = defaultPack());

// Fast, non-spawning filesystem probe for a compatible ONNX Runtime library.
bool ortLibraryPresent(const QString& applicationDir = {});

// Plain-English distro installation guidance when libonnxruntime is missing.
QString ortInstallHint();

} // namespace putgd::paddleModel
