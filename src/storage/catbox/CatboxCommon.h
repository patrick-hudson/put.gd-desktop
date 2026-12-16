#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QtGlobal>

namespace putgd::catbox {
// Catbox and Litterbox destinations: public third-party hosts the user doesn't control.
// Catbox keeps files (anonymously until two years without views, or permanently with the
// user's userhash, which also lets History delete them); Litterbox keeps them 1 to 72 hours
// and never deletes early. Qt Core only: the resident and Settings link no network code;
// every request runs in putgd-catbox-worker.
inline const QString catboxId = QStringLiteral("catbox");
inline const QString litterboxId = QStringLiteral("litterbox");
inline bool isCatboxFamily(const QString& provider) { return provider == catboxId || provider == litterboxId; }

inline const QString catboxApiUrl = QStringLiteral("https://catbox.moe/user/api.php");
inline const QString litterboxApiUrl = QStringLiteral("https://litterbox.catbox.moe/resources/internals/api.php");
// The only hosts a returned link may name (outside a loopback test fixture).
inline const QString catboxFileHost = QStringLiteral("files.catbox.moe");
inline const QString litterboxFileHost = QStringLiteral("litter.catbox.moe");

// The hosts' own limits, in 1024 units as put.gd shows sizes.
inline constexpr qint64 catboxMaximumBytes = 200LL * 1024 * 1024;
inline constexpr qint64 catboxGifMaximumBytes = 20LL * 1024 * 1024;
inline constexpr qint64 litterboxMaximumBytes = 1024LL * 1024 * 1024;

inline QString userhashKey() { return QStringLiteral("userhash"); }

// Litterbox's expiry choices, in the API's own words.
const QStringList& expiries();
// "1 hour", "12 hours", …
QString expiryLabel(const QString& expiry);
// Seconds an expiry choice keeps a file.
qint64 expirySeconds(const QString& expiry);

// The service's name as Settings and messages use it.
QString serviceName(const QString& provider);
QJsonObject defaults(const QString& provider);
const QStringList& settingKeys(const QString& provider);
// A literal loopback HTTP address: only a test fixture may stand in for the service.
bool isLoopbackUrl(const QString& urlText);
Error validateSettings(const QString& provider, const QJsonObject& settings);
// A userhash as Catbox issues it: letters and digits, nothing that could carry other text.
bool validUserhash(const QString& userhash);
// Whether Catbox uploads with the destination's userhash.
inline bool usesUserhash(const QString& provider, const QJsonObject& settings) {
    return provider == catboxId && settings.value("useUserhash").toBool();
}

// Extensions both hosts refuse; "doc*" covers .doc, .docx, .docm and the rest. The provider
// hands these and the size limits to ProviderCapabilities, whose fileProblem applies them.
const QStringList& refusedTypes();
inline qint64 maximumBytes(const QString& provider) { return provider == litterboxId ? litterboxMaximumBytes : catboxMaximumBytes; }

// The link a successful upload's reply carries, checked strictly: one https address on the
// service's file host, a single path segment of letters, digits and one extension, nothing
// else. A loopback fixture may answer with plain HTTP on its own host. Empty when the reply
// is anything else; `why` then says what was wrong, in words that hold no reply text.
QString acceptedLink(const QString& provider, const QJsonObject& settings, const QString& replyText, QString* why = nullptr);
// The stored file's name in a link acceptedLink returned ("eh871k.png"), which deletion sends.
QString fileNameOfLink(const QString& link);
// Reply text a message may quote: one line, printable, at most `limit` characters.
QString quotable(const QString& text, int limit = 160);

// SetupService's named-credential contract: Catbox keeps one optional value, its userhash.
Error namedCredentials(const QJsonObject& profile, const QMap<QString, QString>& values, QStringList* names = nullptr);
}
