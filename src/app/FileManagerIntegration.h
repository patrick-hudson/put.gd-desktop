#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QStringList>
namespace putgd {
// "Upload with put.gd" in file managers (#1105), and beside it "Upload encrypted
// with put.gd" (#2119): the per-user files put.gd
// writes. DEB and RPM menu files and plugins are system files; the system
// install adds only its GNOME desktop icons (DING) script and its COSMIC entry
// here. The AppImage writes every per-user entry through a stable launcher in
// <dataRoot>/file-manager, which also holds each installation's owned-files
// record (<installation>.owned) and version stamp (<installation>.stamp).
struct FileManagerContext {
 QString home,dataHome,configHome,dataRoot; // XDG roots and put.gd's data root (owned-files record and version stamp live there)
 QString installation;                       // host::installationClass()
 QString appImage;                           // $APPIMAGE, read only when installation=="appimage"
 QString systemLauncher=QStringLiteral("/usr/bin/putgd-launcher");
 QString iconSource;                         // putgd.svg to copy next to the AppImage launcher
 bool enabled=true;                          // Settings::fileManagerMenu; ignored for "system"
 QString version;                            // putgd::buildVersion()
 // What the system has, for tests; empty asks the system. dataDirs: XDG_DATA_DIRS
 // (system menu files, DING, COSMIC Files). libraryDirs: where /usr/lib*
 // <dir>/nautilus/extensions-4, caja/extensions-2.0 and peony-extensions hold
 // put.gd's plugins. searchPath: PATH, for the file-manager programs.
 QStringList dataDirs,libraryDirs;
 QString searchPath;
 QString desktop,kdeVersion;                 // XDG_CURRENT_DESKTOP and KDE_SESSION_VERSION, for tests; empty asks the environment
 QString cgroupFile=QStringLiteral("/proc/self/cgroup"); // what the AppImage launcher reads
 QString userRuntime; // the login's runtime directory, where its user manager listens; empty: /run/user/<uid>
 QString stateRoot;   // put.gd's state folder, for entries moved aside (#2132); empty: logging::stateRoot()
 QString replacedStamp; // tests: the backup folder's name under file-manager-replaced; empty: the current UTC time
 uint systemOwner=0;    // who owns the package's menu files and their folders: root; tests use their own uid
 QString procRoot;      // tests: where running processes are listed; empty: /proc (#2138, plugins loaded by a running Files or Caja)
};
struct FileManagerResult {
 Error error;               // e.g. {"cosmic_context_actions_unparseable",...}: nothing written to that file
 bool firstRun=false;       // no version stamp existed for this installation identity; stamp now written
 bool announce=false;       // AppImage firstRun, on a desktop where it has an entry: say so. DEB/RPM never announce
 QStringList written,removed,skipped; // absolute paths: changed now; removed; not written (a duplicate, or a file put.gd does not manage)
 QStringList restartable;   // firstRun only: the session's own file manager, at most one, when it may need a restart. "pcmanfm"/"pcmanfm-qt" with the AppImage's FileManager-Actions entry
 QString launcher;          // the stable launcher script (AppImage)
 QJsonObject toJson() const;
};
class FileManagerIntegration {
public:
 static FileManagerResult apply(const FileManagerContext&);
 // Arms or stops the integration's own user-manager path unit + cleanup service
 // (AppImage only; separate from LoginStartup's). Context-free tests don't touch systemd.
 // No user manager is no error: an entry used after the image is gone removes
 // the entries itself. A failure's details name the stage, exit status and reason.
 static Error monitor(const FileManagerContext&,bool enabled);
 // Whether this failure should be announced: once until it changes or clears
 // (no error), across resident starts. It stays in the log and diagnostics each time.
 static bool announceOnce(const FileManagerContext&,const Error&);
 // What the cleanup service runs when the AppImage is gone: remove owned files and our COSMIC entry only.
 // The service itself runs the launcher's shell copy (no put.gd binary is left
 // then), which also removes the commands in ~/.local/bin, the icon copy and put.gd's own notes
 // (#2939); this is its menu cleanup in process, for any put.gd resident.
 static Error cleanupIfMissing(const FileManagerContext&);
 // The menu labels and the per-user file paths, for tests and diagnostics.
 static QString label();
 static QString encryptedLabel(); // #2119: the entry that uploads encrypted links
 // #2132: the menu file the package installs at <XDG data dir>/<relative>, byte for byte; empty for another path.
 static QByteArray packagedMenu(const QString& relative);
 // #2136: the per-user menu file at <relative> as an earlier AppImage wrote it from that file's
 // earlier template, with this context's launcher and icon; empty where there is none. For tests.
 static QByteArray earlierMenuForTesting(const FileManagerContext&,const QString& relative);
 // #2132: this context's AppImage launcher as #2119's build wrote it, before entries carried hashes; for tests.
 static QByteArray earlierLauncherForTesting(const FileManagerContext&);

 // #2136: the marker that hides "Upload encrypted with put.gd" in file managers that can
 // hide it, <dataRoot>/file-manager/encrypted-entry-hidden (src/filemanager/encrypted-entry.h).
 // dataRoot here is always <XDG data home>/putgd, the path the menus read, even when the
 // resident's own data root is still a legacy folder.
 static QString encryptedEntryMarker(const QString& dataRoot);
 // The data home the menus read the marker under: XDG_DATA_HOME when absolute, else home/.local/share.
 static QString encryptedEntryDataHome(const QString& xdgDataHome,const QString& home);
 // Writes the marker, its one line `why` (a provider ID, or no-destination), when hidden, and
 // removes it when not. Only a change touches the file; `changed` says whether one did.
 static Error setEncryptedEntryHidden(const QString& dataRoot,bool hidden,const QString& why,bool* changed=nullptr);
 // "Other uploads go to": <dataRoot>/file-manager/upload-images-only (PUTGD_FM_IMAGES_ONLY), which
 // the Nautilus, Caja and Peony plugins read to offer "Upload with put.gd" only for the types
 // Upload with put.gd's destination takes, while it takes only some and links no other.
 static QString imagesOnlyMarker(const QString& dataRoot);
 // Writes the marker with `types` (lowercase extensions, one per line), or removes it when empty.
 static Error setImagesOnly(const QString& dataRoot,const QStringList& types,bool* changed=nullptr);
 // The /bin/sh -c script that restarts a restartable file manager, its name as $1; empty for any other name.
 static QString restartScript(const QString& name);
 // #2138 L1: the folders a running resident watches to apply again when a package is installed,
 // upgraded or removed: each system folder a pass reads, or while it is missing, the nearest
 // folder above it that exists, up to its data or library root (or above a root that doesn't exist yet).
 static QStringList watchedDirectories(const FileManagerContext&);
 static QString launcherPath(const FileManagerContext&);
 static QString cosmicPath(const FileManagerContext&);
};
}
