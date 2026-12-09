#include "CatboxCommon.h"
#include <QRegularExpression>
#include "putgd/strings/storage.h"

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
    if (expiry == QLatin1String("1h")) return putgd::strings::storage::catbox_common::n1_hour();
    if (expiry == QLatin1String("12h")) return putgd::strings::storage::catbox_common::n12_hours();
    if (expiry == QLatin1String("72h")) return putgd::strings::storage::catbox_common::n72_hours();
    return putgd::strings::storage::catbox_common::n24_hours();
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
    if (!isCatboxFamily(provider)) return invalid(putgd::strings::storage::catbox_common::a_catbox_litterbox_destination());
    const auto& keys = settingKeys(provider);
    for (auto it = settings.begin(); it != settings.end(); ++it)
        if (!keys.contains(it.key())) return invalid(putgd::strings::storage::catbox_common::settings_unknown_field(serviceName(provider), it.key().left(64)));
    // Every field is required, as the schema says: the helper has no defaults of its own.
    for (const auto& key : keys)
        if (!settings.contains(key)) return invalid(putgd::strings::storage::catbox_common::settings_missing_field(serviceName(provider), key));
    // The service's own address only; a literal loopback fixture stands in for it in tests.
    const auto api = settings.value("apiUrl").toString();
    const auto expected = provider == litterboxId ? litterboxApiUrl : catboxApiUrl;
    if (settings.contains("apiUrl") && (!settings.value("apiUrl").isString() || (api != expected && !isLoopbackUrl(api))))
        return invalid(putgd::strings::storage::catbox_common::settings_api_url(serviceName(provider), expected));
    if (provider == catboxId && settings.contains("useUserhash") && !settings.value("useUserhash").isBool())
        return invalid(putgd::strings::storage::catbox_common::choose_anonymous_uploads_uploads_with());
    if (provider == litterboxId && settings.contains("expiry") && !expiries().contains(settings.value("expiry").toString()))
        return invalid(putgd::strings::storage::catbox_common::choose_how_litterbox_keeps_files());
    const auto ranged = [&](const char* key, int low, int high) {
        if (!settings.contains(QLatin1String(key))) return true;
        const auto value = settings.value(QLatin1String(key));
        return value.isDouble() && value.toDouble() == double(value.toInteger()) && value.toInteger() >= low && value.toInteger() <= high;
    };
    if (!ranged("connectTimeoutMs", 1000, 120000)) return invalid(putgd::strings::storage::common::connect_timeout_must_be_1());
    if (!ranged("requestTimeoutMs", 1000, 3600000)) return invalid(putgd::strings::storage::common::request_timeout_must_be_1());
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
    const auto fail = [&](const QString& reason) { if (why) *why = reason; return QString(); };
    const auto text = replyText.trimmed();
    if (text.isEmpty()) return fail(putgd::strings::storage::catbox_common::the_reply_was_empty());
    if (text.size() > 512) return fail(putgd::strings::storage::catbox::the_reply_was_too_to());
    for (const auto c : text) if (c.unicode() <= 0x20 || c.unicode() >= 0x7f) return fail(putgd::strings::storage::catbox_common::the_reply_was_a_single());
    const QUrl url(text, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()) return fail(putgd::strings::storage::catbox_common::the_reply_was_an_address());
    const auto api = settings.value("apiUrl").toString();
    const bool fixture = isLoopbackUrl(api);
    const QUrl apiUrl(api, QUrl::StrictMode);
    if (fixture) {
        // A test fixture answers with its own host, over the scheme it was reached with.
        if (url.scheme() != QLatin1String("http") || url.host() != apiUrl.host() || url.port() != apiUrl.port()) return fail(putgd::strings::storage::catbox_common::the_link_was_on_the());
    } else {
        const auto host = provider == litterboxId ? litterboxFileHost : catboxFileHost;
        if (url.scheme() != QLatin1String("https")) return fail(putgd::strings::storage::common::the_link_was_an_https());
        if (url.host() != host || url.port() != -1) return fail(putgd::strings::storage::catbox_common::the_link_was_on_the_2());
    }
    if (!url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return fail(putgd::strings::storage::common::the_link_carried_more_than());
    static const QRegularExpression path(QStringLiteral("\\A/[A-Za-z0-9]{1,64}(\\.[A-Za-z0-9]{1,16})?\\z"));
    if (!path.match(url.path(QUrl::FullyEncoded)).hasMatch()) return fail(putgd::strings::storage::common::the_link_did_name_one());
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
        return {QStringLiteral("credential_invalid"), putgd::strings::storage::catbox_common::litterbox_uploads_are_anonymous_keep(), {}};
    }
    if (provider != catboxId) return {QStringLiteral("credential_invalid"), putgd::strings::storage::catbox_common::a_catbox_destination(), {}};
    if (names) *names = {userhashKey()};
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (it.key() != userhashKey()) return {QStringLiteral("credential_invalid"), putgd::strings::storage::catbox_common::unknown_credential_field_catbox(), {}};
        // An empty value clears the stored userhash.
        if (!it.value().isEmpty() && !validUserhash(it.value()))
            return {QStringLiteral("credential_invalid"), putgd::strings::storage::catbox_common::that_doesnt_look_like_a(), {}};
    }
    return {};
}
}
