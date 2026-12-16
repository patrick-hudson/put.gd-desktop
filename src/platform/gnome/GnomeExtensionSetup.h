#pragma once
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

// The per-user setup a GNOME 50 session needs: the Shell extension's files
// (a package's system copy, or the copy this AppImage carries) and its entry in
// org.gnome.shell enabled-extensions. Everything here runs in the user's session;
// a package's post-install script runs as root and cannot set per-user GNOME state.
//
// Appending to enabled-extensions before the login that makes the Shell discover
// a new extension is what turns "install, log out, enable" into "install, log
// out". Proven on a real GNOME 50.1 session on 2026-11-08 (issue records in the
// PR): `gnome-extensions enable` refuses an extension the Shell has not scanned,
// but the setting is read at the next start of the Shell.
namespace putgd::gnome {
inline constexpr char extensionUuid[]="putgd@put.gd";
// A marker put.gd writes next to a copy it installed. Anything else in that
// directory, or a copy whose files changed, is treated as someone else's.
inline constexpr char copyMarkerName[]=".putgd-managed";

// Who can see this: capabilities.helper.setup, the desktop.setup session method,
// putgd-cli and the MCP helper. `code` is non-empty when the state needs the user.
struct SetupStatus {
 QString state;
 QString code;
 QString message;
 QJsonObject details;
 bool needsUser()const{return !code.isEmpty();}
 QJsonObject toJson()const;
};

// The Shell's answer to org.gnome.Shell.Extensions: version property and
// GetExtensionInfo for our uuid. An empty extension means the Shell has not
// discovered it yet (no login since the files arrived).
struct ShellFacts {
 QString version;
 QJsonObject extension;
};
struct ProcessResult {
 bool started=false;
 int exitCode=-1;
 QString standardOutput;
 QString standardError;
};

struct SetupInputs {
 QString dataHome;
 QStringList dataDirs;
 // The running AppImage's own copy of the extension; empty for a native install.
 QString bundledDir;
 int packagedVersion=0;
 std::function<ShellFacts()> shell;
 // Every `gsettings` call runs with this: the resident's environment with HOME, the
 // XDG directories and DCONF_PROFILE as the running dconf-service has them (unset
 // where it has none), so it reads the database dconf-service writes.
 QProcessEnvironment settingsEnvironment;
 // False when dconf-service's environment couldn't be read. enabled-extensions is
 // then never written.
 bool settingsConfirmed=false;
 std::function<ProcessResult(const QProcessEnvironment&,const QStringList&)> gsettings;
};

// Runs in the session (from a worker thread; blocking). Idempotent: repeating it
// with nothing to do changes no file or setting.
SetupStatus runExtensionSetup(const SetupInputs&);
// Removes a put.gd-owned user copy (exact files, then the directory) and its
// enabled-extensions entry. Never touches a copy put.gd didn't install.
SetupStatus removeOwnedUserCopy(const SetupInputs&);
// What the setup APIs and the notice report: the last run's result combined with
// what the Shell has loaded. Pure, so every combination is testable without a Shell.
SetupStatus reportedSetup(const SetupStatus& last,bool helperReady,int loadedVersion,int packagedVersion);
// Inputs from the resident's environment, the systemd user manager's (empty when it
// didn't answer) and dconf-service's (empty when it couldn't be read). dataHome and
// dataDirs, where the Shell finds extension files, follow the manager's HOME,
// XDG_DATA_HOME and XDG_DATA_DIRS, or the resident's own. dconf-service's values feed
// only settingsEnvironment.
SetupInputs setupInputs(const QProcessEnvironment& resident,const std::optional<QProcessEnvironment>& session,const std::optional<QProcessEnvironment>& dconfService);
// The bus and /proc lookups that find dconf-service's environment, replaceable in tests.
struct DconfServiceLookup {
 // The unique name that owns ca.desrt.dconf, starting it first; empty on failure.
 std::function<QString()> owner;
 std::function<std::optional<uint>(const QString& uniqueName)> pid;
 std::function<std::optional<uint>(const QString& uniqueName)> uid;
 // /proc/<pid>/environ, only when the process is this user's.
 std::function<std::optional<QByteArray>(uint pid)> environ;
};
// dconf-service's environment: its owner's PID and UID (this user's only), then its
// /proc environment. Empty when any step fails or the owner changed meanwhile.
std::optional<QProcessEnvironment> dconfServiceEnvironment(const DconfServiceLookup&);
// The real environment: host paths, the host's gsettings and the session bus.
// Blocking (it reads the systemd user session's environment), so a worker's job.
SetupInputs defaultSetupInputs();
// Whether a put.gd-owned copy's marker is in the session's data directory.
bool ownedCopyMarkerExists(const SetupInputs&);

// GVariant text-format helpers used on `gsettings get` output. Exposed for tests.
std::optional<QStringList> parseStringList(const QString& text);
std::optional<QString> appendToStringList(const QString& text,const QString& value);
}
