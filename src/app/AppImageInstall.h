#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <functional>
namespace putgd::appimage {
// The in-app AppImage update (#293 phase 3): the file work, without network.
// putgd-cli --install-update fetches and calls these; the resident only reads
// the record and settles the backup at its next start.
//
// The new image is assembled in a private staging folder beside the running
// one (.putgd-update-XXXXXX, so the #307 login script's putgd-*.AppImage scan
// never sees it), verified against the release's SHA256SUMS line, and renamed
// onto the same path. The old image stays as a hidden hard link (or copy),
// .putgd-update-backup-<version>.AppImage, until the new version has started
// once. Nothing else in the folder is touched.

inline constexpr char stagingPrefix[]=".putgd-update-";
inline constexpr char backupPrefix[]=".putgd-update-backup-";
// No AppImage of ours comes near this; a larger download is not ours.
inline constexpr qint64 maximumImageBytes=512LL*1024*1024;

struct Image {
 QString path,directory;
 qint64 size=0;
 QString updateInformation;
};
// What inspect asks the system about the image and its folder: whether this
// user owns the file, whether the folder is on a read-only file system, and
// whether this user can write to it. Test seam: CI can't make another user's
// file or a read-only mount, so tests pass their own answers. An empty probe
// asks the system.
struct Access {
 std::function<bool(const QString& file)> ownedByUser;
 std::function<bool(const QString& directory)> readOnly;
 std::function<bool(const QString& directory)> writable;
};
#ifdef Q_OS_UNIX
// The system's answers: getuid() against the file's owner, statvfs()
// ST_RDONLY, access(W_OK|X_OK).
Access hostAccess();
#endif
// The running image at path ($APPIMAGE): a regular file the user owns, with
// the AppImage type 2 magic, in a writable folder with room for another
// requiredBytes. Refusals: update_install_unavailable, update_image_not_writable
// (another user's file, a read-only file system, a folder this user can't
// write), update_disk_full.
Image inspect(const QString& path,qint64 requiredBytes,Error&,const Access& access={});
// ELF and the AppImage type 2 magic ("AI\x02" at offset 8).
bool isAppImage(const QString& path);
// Lowercase hex SHA-256 of the file; empty when it cannot be read.
QString sha256(const QString& path);
// The hash SHA256SUMS lists for name ("<hex>  <name>" or "<hex> *<name>"), or
// empty when it lists none or lists it twice.
QString sumsLine(const QByteArray& sums,const QString& name);
// The candidate is the release's file: the SHA256SUMS hash, an AppImage, and
// the same update information as the running image. update_verification_failed
// says which check failed; nothing has changed on disk.
Error verify(const QString& candidate,const QString& expectedSha256,const QString& updateInformation);
// A hard link to source at destination, or a copy where links are refused.
bool linkOrCopy(const QString& source,const QString& destination,bool* copied=nullptr);

// Installs candidate (already verified) at image.path: same mode as the old
// file, synced, old image kept as the backup, rename() onto the path, folder
// synced. Returns the backup's record {path, device, inode, size, mtime,
// copied}; on failure the old image is still at its path.
QJsonObject swap(const QString& candidate,const Image& image,const QString& previousVersion,Error&);

// <stateRoot>/update-install.json: {schemaVersion, staging, installed, backup, restored}.
QString statePath(const QString& stateRoot);
QJsonObject readState(const QString& stateRoot);
bool writeState(const QString& stateRoot,const QJsonObject& state);
// Whether state records an installed update at runningImage that still waits
// for a restart into its version (false once settled, or for another path or
// already-running version).
bool restartRequired(const QJsonObject& state,const QString& runningImage,const QString& runningVersion);
// Clears an obsolete installed/backup record in state when runningVersion
// differs from installed.version at runningImage and the recorded backup was
// moved back, the install had already settled (#2334), or the on-disk file's
// sha256 no longer matches installed.sha256. Leaves files on disk untouched.
bool reconcileObsolete(QJsonObject& state,const QString& runningImage,const QString& runningVersion);
// Resident start: removes a staging folder an interrupted install left; once
// runningVersion runs from the installed path, removes the recorded backup if
// it is still the file put.gd made (by path, inode, size and mtime, without
// st_dev because btrfs assigns a new device number per mount) and marks the
// install settled (also when no backup was made, e.g. method "none"). When the
// recorded backup file is still on disk and only the comparison or removal
// failed, the backup note stays. When the installed path holds the recorded
// backup again (the user moved it back), the install is forgotten and recorded
// as restored {image, version, runningVersion}; no file is removed. When a
// different version runs from the same path after an earlier install settled
// (#2334), or a pending install's recorded sha256 no longer matches the file on
// disk, the obsolete record is cleared and any backup file stays. When no
// update or rollback is open, removes older .putgd-update-backup-VERSION.AppImage
// files left beside the running AppImage by earlier updates. Returns the state
// after that.
QJsonObject settle(const QString& stateRoot,const QString& runningImage,const QString& runningVersion,
                   const std::function<bool(const QString&)>& ownedByUser={});
// Removes a staging folder put.gd made: a directory, not a link, named
// .putgd-update-XXXXXX, holding regular files only.
bool removeStaging(const QString& path);
}
