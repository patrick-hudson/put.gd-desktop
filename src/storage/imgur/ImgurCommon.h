#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace putgd::imgur {
// Imgur: a public image host the user doesn't control. Imgur issues no API keys anyone can get,
// so put.gd uploads the way a person does: through imgur.com's own upload page, in the user's
// installed browser driven headless (Chromium over --remote-debugging-pipe, Firefox over
// WebDriver BiDi), anonymously or signed in to a browser profile put.gd keeps for it. This is
// outside Imgur's sanctioned API: Imgur may change the page or object at any time, and Settings
// and the docs say so. Qt Core only: the resident and Settings link no browser code; every
// request runs in putgd-imgur-worker.
inline const QString providerId = QStringLiteral("imgur");
inline const QString serviceName = QStringLiteral("Imgur");
inline const QString uploadUrl = QStringLiteral("https://imgur.com/upload");

// What Imgur takes (measured live, 2026-12-08): PNG, JPEG, GIF and APNG. It refuses WebP, BMP and
// TIFF even though its page lists them, and drops AVIF and HEIC without a word, so put.gd checks
// the type itself before a browser starts. A PNG over about 5 MB comes back as a JPEG.
const QStringList& acceptedTypes();
// Imgur's own limits, in 1024 units: anonymous uploads take still images up to 20 MiB and GIFs up
// to 200 MiB; signed in, 50 MiB and 400 MiB.
inline constexpr qint64 anonymousImageBytes = 20LL * 1024 * 1024;
inline constexpr qint64 anonymousGifBytes = 200LL * 1024 * 1024;
inline constexpr qint64 signedInImageBytes = 50LL * 1024 * 1024;
inline constexpr qint64 signedInGifBytes = 400LL * 1024 * 1024;

// Settings: account ("anonymous" or "signedIn"), browser ("auto", "chromium" or "firefox"),
// browserPath (an absolute path to a Chromium-family or Firefox executable, empty for the one
// found on PATH), uploadUrl (imgur.com's upload page; only a test fixture may use a literal
// loopback address) and requestTimeoutMs.
QJsonObject defaults();
const QStringList& settingKeys();
Error validateSettings(const QJsonObject& settings);
inline bool signedIn(const QJsonObject& settings) { return settings.value("account").toString() == QLatin1String("signedIn"); }
bool isLoopbackUrl(const QString& urlText);

// The browser kinds put.gd drives, and the executable names it looks for on PATH, preferred first:
// Chromium is about 2 s faster per upload, so it goes first when both are installed.
enum class Kind { None, Chromium, Firefox };
QString kindName(Kind);
struct Candidate { QString name; Kind kind; };
const QList<Candidate>& browserNames();
// The kind of browser an executable is, by its file name (after resolving symlinks): a Snap
// launcher in /snap/bin is its snap's name.
Kind kindOf(const QString& executable);
// The snap an executable runs (/snap/bin/firefox → "firefox"), or empty.
QString snapName(const QString& executable);
// The /snap/bin program a distribution's shell wrapper runs (Ubuntu's /usr/bin/firefox), or empty.
// Only a wrapper named for a supported browser (firefox, chromium-browser) that execs that Snap counts.
QString snapBehindWrapper(const QString& executable, const QString& snapRoot = QStringLiteral("/snap/bin"));

// The hosts the page may load anything from; everything else (ads, trackers) is refused. With
// reCAPTCHA's only while a person can see the window.
bool allowedHost(const QString& host, bool visible);

// An image link as Imgur returns it: https://i.imgur.com/<id>.<ext>, the id letters and digits.
// A loopback fixture may answer on its own address. Empty when the link is anything else.
QString acceptedLink(const QString& link, const QJsonObject& settings);
// The id and extension of a link acceptedLink returned.
QString imageId(const QString& link);

// The receipt's objectReference keeps the image's and its album's delete keys (deletehash,
// albumDeletehash). They delete the upload by themselves: History's store keeps them, and
// everything shown outside it gets StorageReceipt::publicReference.

// Reply text a message may quote: one line, printable, at most `limit` characters.
QString quotable(const QString& text, int limit = 160);
}
