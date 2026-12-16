#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace putgd {

// AppImage CLI PATH integration (#2530): manages `putgd` and `putgd-cli` shims
// in ~/.local/bin so terminal users and scripts can invoke put.gd by name
// without shadowing native packages or overwriting user-owned/edited files.
struct CommandLineToolsContext {
 QString home;              // $HOME
 QString dataHome;          // XDG_DATA_HOME (or $HOME/.local/share)
 QString configHome;        // XDG_CONFIG_HOME (or $HOME/.config)
 QString dataRoot;          // put.gd's data root (where cli-path/appimage.owned lives)
 QString installation;      // host::installationClass(): "appimage" or "system"
 QString appImage;          // $APPIMAGE, read only when installation=="appimage"
 QString pathEnv;           // $PATH; when unset (pathEnvSet==false), reads the environment
 bool pathEnvSet = false;   // distinguishes an explicit empty PATH in tests from unset
 bool enabled = true;       // Settings::commandLineTools
 bool isolated = false;     // true when XDG_DATA_HOME / XDG_CONFIG_HOME differ from $HOME defaults
 bool allowIsolated = false; // explicit isolated-test override (PUTGD_CLI_PATH_ALLOW_ISOLATED=1)
 QString binDir;            // optional override for tests; empty => <home>/.local/bin
 QStringList systemBinDirs; // optional override for tests; empty => /usr/bin, /usr/local/bin and non-home PATH dirs
};

struct CommandLineToolsResult {
 QString state;            // not_appimage | skipped_isolated | disabled | native_installed | conflict | error | active
 bool enabled = true;
 bool inPath = false;
 bool isolated = false;
 QString binDir;           // canonical ~/.local/bin
 QString target;           // canonical $APPIMAGE
 QStringList managed;      // canonical paths of managed shims currently in place
 QStringList written;      // canonical paths created or refreshed in this pass
 QStringList removed;      // canonical paths removed in this pass
 QStringList conflicts;    // canonical paths refused because a non-managed or edited file exists
 QStringList conflictNames; // command names ("putgd", "putgd-cli") that conflicted
 QStringList preserved;    // canonical paths kept on disable/backoff because the user edited them
 QStringList preservedNames;
 QStringList nativePaths;  // detected native/system install binaries outside ~/.local/bin
 Error error;
 QJsonObject toJson() const;
};

class CommandLineTools {
public:
 // Canonicalizes a path even when leaf or intermediate directories do not exist yet,
 // resolving /home <-> /var/home on immutable/Atomic Linux systems.
 static QString canonicalPath(const QString& path);
 // Whether XDG_CONFIG_HOME or XDG_DATA_HOME points outside $HOME's default XDG locations
 // (after canonicalization so /home and /var/home agree).
 static bool isIsolatedSession(const QString& home, const QString& xdgConfigHome, const QString& xdgDataHome);
 // Whether binDir is present in PATH (comparing canonical paths so /home and /var/home agree).
 static bool isDirectoryInPath(const QString& binDir, const QString& pathEnv);
 // Applies the configured state for the current installation and reports the observed status.
 static CommandLineToolsResult apply(const CommandLineToolsContext& context);
 // The managed command names ("putgd", "putgd-cli"), in display order.
 static QStringList commandNames();
 // The owned-shims record path inside dataRoot.
 static QString recordPath(const QString& dataRoot);
};

} // namespace putgd
