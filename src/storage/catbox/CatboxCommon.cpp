#include "CatboxCommon.h"
#include <QRegularExpression>

namespace putgd::catbox {
namespace {
// Literal loopback names only (Qt Core has no address parsing): what a test fixture listens on.
bool loopbackHost(const QString& host) { return QStringList{"127.0.0.1", "::1", "localhost"}.contains(host.toLower()); }
Error invalid(const QString& message) { return {QStringLiteral("settings_invalid"), message, {}}; }
}

const QStringList& expiries() {
    static const QStringList value{QStringLiteral("1h"), QStringLiteral("12h"), QStringLiteral("24h"), QStringLiteral("72h")};
    return value;
}
QString expiryLabel(const QString& expiry) {
    if (expiry == QLatin1String("1h")) return QStringLiteral("1 hour");
    if (expiry == QLatin1String("12h")) return QStringLiteral("12 hours");
    if (expiry == QLatin1String("72h")) return QStringLiteral("72 hours");
    return QStringLiteral("24 hours");
}
qint64 expirySeconds(const QString& expiry) {
    if (expiry == QLatin1String("1h")) return 3600;
    if (expiry == QLatin1String("12h")) return 12 * 3600;
    if (expiry == QLatin1String("72h")) return 72 * 3600;
    return 24 * 3600;
}

QString serviceName(const QString& provider) { return provider == litterboxId ? QStringLiteral("Litterbox") : QStringLiteral("Catbox"); }

QJsonObject defaults(const QString& provider) {
    if (provider == litterboxId)
        return {{"apiUrl", litterboxApiUrl}, {"expiry", QStringLiteral("24h")}, {"connectTimeoutMs", 10000}, {"requestTimeoutMs", 600000}};
    return {{"apiUrl", catboxApiUrl}, {"useUserhash", false}, {"connectTimeoutMs", 10000}, {"requestTimeoutMs", 600000}};
}
const QStringList& settingKeys(const QString& provider) {
    static const QStringList catbox{"apiUrl", "useUserhash", "connectTimeoutMs", "requestTimeoutMs"};
    static const QStringList litterbox{"apiUrl", "expiry", "connectTimeoutMs", "requestTimeoutMs"};
    return provider == litterboxId ? litterbox : catbox;
}

bool isLoopbackUrl(const QString& urlText) {
    const QUrl url(urlText, QUrl::StrictMode);
    return url.isValid() && url.scheme() == QLatin1String("http") && loopbackHost(url.host()) && url.userInfo().isEmpty();
}

Error validateSettings(const QString& provider, const QJsonObject& settings) {
    if (!isCatboxFamily(provider)) return invalid(QStringLiteral("Not a Catbox or Litterbox destination."));
    const auto& keys = settingKeys(provider);
    for (auto it = settings.begin(); it != settings.end(); ++it)
        if (!keys.contains(it.key())) return invalid(serviceName(provider) + " settings have an unknown field: " + it.key().left(64));
    // Every field is required, as the schema says: the helper has no defaults of its own.
    for (const auto& key : keys)
        if (!settings.contains(key)) return invalid(serviceName(provider) + " settings are missing " + key + ".");
    // The service's own address only; a literal loopback fixture stands in for it in tests.
    const auto api = settings.value("apiUrl").toString();
    const auto expected = provider == litterboxId ? litterboxApiUrl : catboxApiUrl;
    if (settings.contains("apiUrl") && (!settings.value("apiUrl").isString() || (api != expected && !isLoopbackUrl(api))))
        return invalid(serviceName(provider) + " uploads go to " + expected + " only.");
    if (provider == catboxId && settings.contains("useUserhash") && !settings.value("useUserhash").isBool())
        return invalid(QStringLiteral("Choose anonymous uploads or uploads with your userhash."));
    if (provider == litterboxId && settings.contains("expiry") && !expiries().contains(settings.value("expiry").toString()))
        return invalid(QStringLiteral("Choose how long Litterbox keeps files: 1, 12, 24 or 72 hours."));
    const auto ranged = [&](const char* key, int low, int high) {
        if (!settings.contains(QLatin1String(key))) return true;
        const auto value = settings.value(QLatin1String(key));
        return value.isDouble() && value.toDouble() == double(value.toInteger()) && value.toInteger() >= low && value.toInteger() <= high;
    };
    if (!ranged("connectTimeoutMs", 1000, 120000)) return invalid(QStringLiteral("Connect timeout must be 1 to 120 seconds."));
    if (!ranged("requestTimeoutMs", 1000, 3600000)) return invalid(QStringLiteral("Request timeout must be 1 second to 1 hour."));
    return {};
}

bool validUserhash(const QString& userhash) {
    // \A and \z: a trailing newline isn't part of a userhash ($ would let one through).
    static const QRegularExpression shape(QStringLiteral("\\A[A-Za-z0-9]{8,128}\\z"));
    return shape.match(userhash).hasMatch();
}

const QStringList& refusedTypes() {
    static const QStringList value{QStringLiteral("exe"), QStringLiteral("scr"), QStringLiteral("cpl"), QStringLiteral("doc*"), QStringLiteral("jar")};
    return value;
}
QString acceptedLink(const QString& provider, const QJsonObject& settings, const QString& replyText, QString* why) {
    const auto fail = [&](const char* reason) { if (why) *why = QString::fromLatin1(reason); return QString(); };
    const auto text = replyText.trimmed();
    if (text.isEmpty()) return fail("the reply was empty");
    if (text.size() > 512) return fail("the reply was too long to be a link");
    for (const auto c : text) if (c.unicode() <= 0x20 || c.unicode() >= 0x7f) return fail("the reply was not a single address");
    const QUrl url(text, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()) return fail("the reply was not an address");
    const auto api = settings.value("apiUrl").toString();
    const bool fixture = isLoopbackUrl(api);
    const QUrl apiUrl(api, QUrl::StrictMode);
    if (fixture) {
        // A test fixture answers with its own host, over the scheme it was reached with.
        if (url.scheme() != QLatin1String("http") || url.host() != apiUrl.host() || url.port() != apiUrl.port()) return fail("the link was not on the test server");
    } else {
        const auto host = provider == litterboxId ? litterboxFileHost : catboxFileHost;
        if (url.scheme() != QLatin1String("https")) return fail("the link was not an https address");
        if (url.host() != host || url.port() != -1) return fail("the link was not on the service's file host");
    }
    if (!url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return fail("the link carried more than a file address");
    static const QRegularExpression path(QStringLiteral("\\A/[A-Za-z0-9]{1,64}(\\.[A-Za-z0-9]{1,16})?\\z"));
    if (!path.match(url.path(QUrl::FullyEncoded)).hasMatch()) return fail("the link did not name one stored file");
    if (why) why->clear();
    return url.toString(QUrl::FullyEncoded);
}

QString fileNameOfLink(const QString& link) {
    const QUrl url(link, QUrl::StrictMode);
    static const QRegularExpression name(QStringLiteral("\\A[A-Za-z0-9]{1,64}(\\.[A-Za-z0-9]{1,16})?\\z"));
    const auto segment = url.path(QUrl::FullyEncoded).mid(1);
    return url.isValid() && name.match(segment).hasMatch() ? segment : QString();
}

QString quotable(const QString& text, int limit) {
    QString out;
    for (const auto c : text.trimmed()) {
        if (out.size() >= limit) { out += QStringLiteral("…"); break; }
        out += c.isPrint() && c != QChar('\n') && c != QChar('\r') ? c : QChar(' ');
    }
    return out.simplified();
}

Error namedCredentials(const QJsonObject& profile, const QMap<QString, QString>& values, QStringList* names) {
    const auto provider = profile.value("provider").toString();
    if (provider == litterboxId) {
        if (names) names->clear();
        if (values.isEmpty()) return {};
        return {QStringLiteral("credential_invalid"), QStringLiteral("Litterbox uploads are anonymous and keep no credentials."), {}};
    }
    if (provider != catboxId) return {QStringLiteral("credential_invalid"), QStringLiteral("Not a Catbox destination."), {}};
    if (names) *names = {userhashKey()};
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (it.key() != userhashKey()) return {QStringLiteral("credential_invalid"), QStringLiteral("Unknown credential field for Catbox."), {}};
        // An empty value clears the stored userhash.
        if (!it.value().isEmpty() && !validUserhash(it.value()))
            return {QStringLiteral("credential_invalid"), QStringLiteral("That doesn't look like a Catbox userhash. Copy it from your Catbox account page: letters and digits only."), {}};
    }
    return {};
}
}
