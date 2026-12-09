#include "UguuCommon.h"
#include "storage/http/HttpCommon.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <cmath>
#include "putgd/strings/storage.h"

namespace putgd::uguu {
namespace {
Error invalid(const QString& message, const QString& field = {}) {
    Error e{QStringLiteral("uguu_settings_invalid"), message, {}};
    if (!field.isEmpty()) e.details["field"] = field;
    return e;
}
bool controlFree(const QString& text) {
    for (const auto c : text) if (c.unicode() < 0x20 || c.unicode() == 0x7f) return false;
    return true;
}
// Host names compare without case; an IP literal compares as written.
QString lowerHost(const QUrl& url) { return url.host(QUrl::FullyEncoded).toLower(); }
bool ipLiteral(const QString& host) {
    static const QRegularExpression v4(QStringLiteral("^[0-9.]+$"));
    return host.contains(':') || v4.match(host).hasMatch();
}
// The host a link may name: the server's own, or a subdomain of it (Uguu's FILE_DOMAIN, such as
// files.example.com for example.com). A sibling is not: without the public suffix list a
// name's owner can't be told apart from a registry's (example.co.uk beside other.co.uk). An IP
// address matches only itself.
bool linkHostAllowed(const QString& link, const QString& server) {
    if (link.isEmpty() || server.isEmpty()) return false;
    if (link == server) return true;
    if (ipLiteral(server) || ipLiteral(link)) return false;
    return link.endsWith('.' + server);
}
}

QJsonObject defaults() {
    return {{"server", QString()}, {"allowInsecureHttp", false}, {"connectTimeoutMs", 10000}, {"requestTimeoutMs", 600000}};
}
const QStringList& settingKeys() {
    static const QStringList value{"server", "allowInsecureHttp", "connectTimeoutMs", "requestTimeoutMs"};
    return value;
}

QString serverAddress(const QString& typed) {
    auto text = typed.trimmed();
    if (text.isEmpty() || !controlFree(text)) return {};
    if (!text.contains(QStringLiteral("://"))) text.prepend(QStringLiteral("https://"));
    QUrl url(text, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !QStringList{"http", "https"}.contains(url.scheme())) return {};
    url.setQuery(QString());
    url.setFragment(QString());
    // A pasted upload address or page of the site comes back to the install's base.
    auto path = url.path();
    static const QRegularExpression tail(QStringLiteral("/(upload(\\.php)?|api(\\.html)?|faq(\\.html)?|index\\.html)?/*$"));
    for (int guard = 0; guard < 4; ++guard) {
        const auto match = tail.match(path);
        if (!match.hasMatch() || match.capturedLength() == 0) break;
        path = path.left(match.capturedStart());
    }
    url.setPath(path);
    return url.toString(QUrl::FullyEncoded);
}

Error validateSettings(const QJsonObject& s) {
    for (auto it = s.begin(); it != s.end(); ++it)
        if (!settingKeys().contains(it.key())) return invalid(putgd::strings::storage::uguu_common::settings_unknown_field(it.key().left(64)));
    if (s.contains("allowInsecureHttp") && !s.value("allowInsecureHttp").isBool()) return invalid(putgd::strings::storage::uguu_common::allow_plain_http_is(), QStringLiteral("allowInsecureHttp"));
    const bool insecure = s.value("allowInsecureHttp").toBool();
    if (s.contains("server")) {
        if (!s.value("server").isString()) return invalid(putgd::strings::storage::uguu_common::enter_your_uguu_servers_address(), QStringLiteral("server"));
        const auto server = s.value("server").toString();
        if (!server.isEmpty()) {
            const QUrl url(server, QUrl::StrictMode);
            if (server.size() > 2048 || !controlFree(server) || !url.isValid() || url.host().isEmpty() || !QStringList{"http", "https"}.contains(url.scheme()) ||
                !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment())
                return invalid(putgd::strings::storage::uguu_common::server_must_be_an_https(), QStringLiteral("server"));
            if (serverAddress(server) != server)
                return invalid(putgd::strings::storage::uguu_common::server_must_be_the_base(), QStringLiteral("server"));
            if (!http::transportAllowed(url, insecure))
                return invalid(putgd::strings::storage::uguu_common::plain_http_needs_allow_plain(), QStringLiteral("server"));
        }
    }
    const auto ranged = [&](const char* key, int low, int high) {
        if (!s.contains(QLatin1String(key))) return true;
        const auto value = s.value(QLatin1String(key));
        return value.isDouble() && value.toDouble() == double(value.toInteger()) && value.toInteger() >= low && value.toInteger() <= high;
    };
    if (!ranged("connectTimeoutMs", 1000, 120000)) return invalid(putgd::strings::storage::common::connect_timeout_must_be_1(), QStringLiteral("connectTimeoutMs"));
    if (!ranged("requestTimeoutMs", 1000, 3600000)) return invalid(putgd::strings::storage::common::request_timeout_must_be_1(), QStringLiteral("requestTimeoutMs"));
    return {};
}

bool plainHttpAddress(const QString& typed) {
    const QUrl url(typed.trimmed(), QUrl::StrictMode);
    return url.isValid() && url.scheme() == QLatin1String("http") && !url.host().isEmpty() && !http::loopbackHost(url.host());
}

QUrl uploadUrl(const QJsonObject& settings) {
    QUrl url(settings.value("server").toString(), QUrl::StrictMode);
    url.setPath(url.path() + QStringLiteral("/upload.php"));
    return url;
}

QString serverLabel(const QJsonObject& settings) {
    const QUrl url(settings.value("server").toString(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()) return putgd::strings::storage::uguu::your_uguu_server();
    return url.port() > 0 ? QStringLiteral("%1:%2").arg(url.host()).arg(url.port()) : url.host();
}

QString acceptedLink(const QJsonObject& settings, const QByteArray& reply, qint64 bytes, QString* why) {
    const auto fail = [&](const QString& reason) { if (why) *why = reason; return QString(); };
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(reply, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) return fail(putgd::strings::storage::uguu_common::the_reply_was_uguus_json());
    const auto object = document.object();
    if (object.value("success") != QJsonValue(true)) return fail(putgd::strings::storage::uguu_common::the_reply_did_report_success());
    const auto files = object.value("files").toArray();
    if (!object.value("files").isArray() || files.size() != 1 || !files.first().isObject()) return fail(putgd::strings::storage::uguu_common::the_reply_did_list_exactly());
    const auto file = files.first().toObject();
    if (file.contains("size")) {
        const auto size = file.value("size").toDouble(-1);
        if (!file.value("size").isDouble() || size != std::floor(size) || size < 0 || size > 9e15 || qint64(size) != bytes)
            return fail(putgd::strings::storage::uguu_common::the_reply_reported_a_different());
    }
    if (!file.value("url").isString()) return fail(putgd::strings::storage::uguu_common::the_reply_carried_no_link());
    const auto text = file.value("url").toString();
    if (text.isEmpty() || text.size() > 1024) return fail(putgd::strings::storage::uguu_common::the_link_was_empty_too());
    for (const auto c : text) if (c.unicode() <= 0x20 || c.unicode() >= 0x7f) return fail(putgd::strings::storage::uguu_common::the_link_was_a_single());
    const QUrl url(text, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()) return fail(putgd::strings::storage::uguu_common::the_link_was_an_address());
    const QUrl server(settings.value("server").toString(), QUrl::StrictMode);
    if (!QStringList{"http", "https"}.contains(url.scheme()) || !http::transportAllowed(url, settings.value("allowInsecureHttp").toBool()))
        return fail(putgd::strings::storage::common::the_link_was_an_https());
    if (url.hasQuery() || url.hasFragment()) return fail(putgd::strings::storage::common::the_link_carried_more_than());
    if (const auto problem = http::returnedAddressProblem(url, server); !problem.isEmpty()) return fail(putgd::strings::storage::uguu_common::the_link_pointed_somewhere_other());
    if (!linkHostAllowed(lowerHost(url), lowerHost(server))) return fail(putgd::strings::storage::uguu_common::the_link_was_on_the());
    // Up to four folders (a FILE_DOMAIN such as example.com/files), then one stored file:
    // Uguu's generated name and the extension it kept, a double one such as .tar.gz included.
    static const QRegularExpression path(QStringLiteral("^(/[A-Za-z0-9_-]{1,64}){0,4}/[A-Za-z0-9]{1,255}(\\.[A-Za-z0-9]{1,32}){0,2}$"));
    if (!path.match(url.path(QUrl::FullyEncoded)).hasMatch()) return fail(putgd::strings::storage::common::the_link_did_name_one());
    if (why) why->clear();
    return url.toString(QUrl::FullyEncoded);
}

QString replyDescription(const QByteArray& reply, int limit) {
    QString text;
    const auto document = QJsonDocument::fromJson(reply);
    if (document.isObject()) text = document.object().value("description").toString();
    else {
        text = QString::fromUtf8(reply).trimmed();
        // An HTML error page (a proxy's 413, say) says nothing a message should repeat.
        if (text.startsWith('<') || text.startsWith('{') || text.startsWith('[')) return {};
    }
    QString out;
    for (const auto c : text.trimmed()) {
        if (out.size() >= limit) { out += QChar(0x2026); break; }
        const bool plain = c.isPrint() && c.category() != QChar::Other_Format;
        out += plain ? c : QChar(' ');
    }
    return out.simplified();
}

bool isNoFileRefusal(const QByteArray& reply) {
    const auto document = QJsonDocument::fromJson(reply);
    if (!document.isObject()) return false;
    const auto object = document.object();
    return object.value("success") == QJsonValue(false) && object.value("errorcode").toInt() == 400 &&
           object.value("description").toString().startsWith(QLatin1String("No input file"));
}

bool isUguuRefusal(const QByteArray& reply) {
    const auto document = QJsonDocument::fromJson(reply);
    return document.isObject() && document.object().value("success") == QJsonValue(false);
}
}
