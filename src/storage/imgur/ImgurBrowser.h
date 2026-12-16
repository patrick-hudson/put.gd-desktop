#pragma once
// The browser leg of putgd-imgur-worker: one installed browser started for one request, driven
// over its own automation channel, and ended with the request. Worker-only; blocking calls with
// deadlines (the worker serves one request and has nothing else to do meanwhile).
//
// Chromium-family browsers speak the DevTools protocol over --remote-debugging-pipe: fds 3 and
// 4, NUL-delimited JSON. No port is opened, so no other local process can attach; `flatpak run` hands
// the two fds through to a Flatpak one. Firefox speaks
// WebDriver BiDi over a WebSocket on a loopback port it picks (--remote-debugging-port=0) and
// prints on stderr. Both get the same page hook, the same host allow-list and the same calls.
#include "ImgurCommon.h"
#include "core/Error.h"
#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <sys/types.h>

namespace putgd::imgur {
// A browser on this computer.
struct Browser {
    QString name, path, snap;
    Kind kind = Kind::None;
    // A Flatpak: path is the flatpak program, flatpak the application ID (org.mozilla.firefox),
    // flatpakInstallation the installation `flatpak info` named ("user", "system" or another's name), and
    // launcher its exported <installation>/exports/bin/<id>, the program a person chooses for it.
    QString flatpak, flatpakInstallation, launcher;
    // The desktop's default web browser, which Automatic tries first.
    bool isDefault = false;
    bool sandboxed() const { return !snap.isEmpty() || !flatpak.isEmpty(); }
    QJsonObject toJson() const;
};
// The desktop's default web browser: the x-scheme-handler/https (then http) handler that mimeapps.list
// names, in the XDG lookup order (the desktop's own list first), and its .desktop entry. `browser` is set
// only when put.gd can drive it: a Chromium-family browser or Firefox from the distribution or a Snap, or
// one of flatpakBrowsers().
struct DefaultBrowser {
    QString desktopId, name;
    std::optional<Browser> browser;
    QJsonObject toJson() const;
};
std::optional<DefaultBrowser> defaultBrowser(const QProcessEnvironment&);
// Every supported browser: the desktop's default first when put.gd can drive it, then those on PATH,
// preferred first, then flatpakBrowsers().
QList<Browser> detect(const QProcessEnvironment&);
// Chromium, Chrome, Brave, Edge, Vivaldi and Firefox installed with Flatpak, preferred first, as `flatpak` itself
// reports them: the installation `flatpak run` uses and the permissions with every override applied.
// Listed only with network access, without which the sandbox can't reach Imgur (nor Firefox's loopback
// BiDi socket).
QList<Browser> flatpakBrowsers(const QString& flatpakProgram, const QProcessEnvironment&);
// The words before the browser's own arguments for a Flatpak: run, the installation, the ID.
QStringList flatpakRunArguments(const Browser&);
// The one a destination's settings choose: browserPath, else the first of the chosen kind.
Browser choose(const QJsonObject& settings, const QProcessEnvironment&, Error&);

// Where a browser keeps a destination's sign-in (0700), and where a run's own files go. A Snap
// browser can read neither a hidden folder in home nor /tmp, so both live under
// ~/snap/<snap>/common/putgd/ for one; a Flatpak's under ~/.var/app/<id>/putgd/, its own folder.
// A Snap's ~/snap/<snap>/common/putgd or a Flatpak's ~/.var/app/<id>/putgd; empty for any other browser.
QString sandboxFolder(const Browser&, const QProcessEnvironment&);
QString signInProfile(const Browser&, const QString& profileId, const QProcessEnvironment&);
// Every existing folder that can hold a destination's sign-in: put.gd's own for each browser kind, and each
// Snap's under ~/snap and each Flatpak's under ~/.var/app. Sign-out deletes them all.
// A folder reached through a link (a profile someone moved to another disk) is never deleted; it is listed
// in `linked`, when given.
QStringList signInProfiles(const QString& profileId, const QProcessEnvironment&, QStringList* linked = nullptr);
// A new private folder for one run (a throwaway profile, a copy of the image for a Snap); empty on failure.
QString runFolder(const Browser&, const QProcessEnvironment&);

// One browser process in its own process group, killed with the worker (PR_SET_PDEATHSIG) and,
// whole group, when the session ends: memory measurement counts any child left behind.
class Session {
public:
    struct Options {
        Browser browser;
        QString profile;
        bool visible = false;
        // Refuse every request to a host outside the allow-list (ads, trackers). Off for sign-in,
        // where a person may use Google or Apple.
        bool allowList = true;
        // A test fixture standing in for imgur.com (a literal loopback http address): the one origin
        // besides Imgur's own https hosts that the page may reach. Empty in production.
        QUrl fixtureOrigin;
        QProcessEnvironment environment;
        const std::atomic_bool* cancelled = nullptr;
    };
    static std::unique_ptr<Session> start(const Options&, Error&);
    virtual ~Session();
    // The page hook reports every api.imgur.com/3/album and /3/upload exchange the page makes:
    // {m, u, s, b, a} (method, URL, status, body, the request's Authorization header), and each call as it
    // starts as {m, u, p:"start", a}, so a call that went out but never answered is still known.
    QList<QJsonObject> reports;
    // Loads a page; doesn't wait for it.
    virtual bool navigate(const QString& url, Error&) = 0;
    // Runs an expression in the page that yields a string (or a promise of one) and gives it back.
    virtual QString evaluate(const QString& expression, int timeoutMs, Error&) = 0;
    // Puts a file into the page's file input as a person choosing it would.
    virtual bool setFile(const QString& selector, const QString& path, Error&) = 0;
    // Handles the browser's events (requests to allow or refuse, hook reports) for up to `ms`.
    // False once the browser has gone (the person closed the window) or was cancelled.
    virtual bool pump(int ms) = 0;
    // Asks the browser to close, then ends its whole process group.
    void close();
    bool gone() const { return gone_; }
    qint64 pid() const { return pid_; }
    // Whether the page may load this address: Imgur's own https hosts, the fixture origin, inline data.
    bool allowed(const QUrl&) const;
protected:
    Options options_;
    pid_t pid_ = -1;
    // The browser's process group: the guardian's, which it leads.
    pid_t group_ = -1;
    // The write end of the guardian's pipe: when this worker ends, however it ends, the guardian
    // sees the pipe close and kills the browser's whole process group.
    int guardian_ = -1;
    pid_t guardianPid_ = -1;
    bool gone_ = false;
    bool cancelled() const { return options_.cancelled && options_.cancelled->load(); }
    virtual void requestClose() = 0;
    void reap(int graceMs);
    friend struct Launch;
};
}
