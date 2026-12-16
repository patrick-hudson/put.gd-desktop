#include "DavCommon.h"
#include "storage/http/HttpCommon.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringList>
#include "putgd/strings/storage.h"
namespace putgd::dav {
QJsonObject nextcloudDefaults() {
    return {{"server", ""}, {"folder", "put.gd"}, {"allowInsecureHttp", false}, {"accountName", ""}};
}
QJsonObject webdavDefaults() {
    return {{"address", ""}, {"linkBase", QJsonValue::Null}, {"allowInsecureHttp", false}};
}
QJsonObject defaults(const QString& provider) { return provider == nextcloudId ? nextcloudDefaults() : webdavDefaults(); }
namespace {
QUrl parsed(const QString& typed) {
    auto text = typed.trimmed();
    if (text.isEmpty()) return {};
    if (!text.contains("://")) text = "https://" + text;
    QUrl url(text, QUrl::TolerantMode);
    if (!url.isValid() || url.host().isEmpty() || !QStringList{"http", "https"}.contains(url.scheme().toLower())) return {};
    url.setScheme(url.scheme().toLower());
    url.setHost(url.host().toLower());
    url.setUserInfo({});
    url.setQuery(QString());
    url.setFragment({});
    return url;
}
bool controlFree(const QString& text) {
    for (const auto c : text) if (c.unicode() < 0x20 || c.unicode() == 0x7f) return false;
    return true;
}
// An address a destination keeps: http(s), a host, no user, query or fragment, and plain
// HTTP only where the custom uploader's rule allows it (loopback, or the switch on).
enum class AddressProblem { None, NotText, Missing, Shape, PlainHttp };
AddressProblem addressProblem(const QJsonValue& value, bool allowInsecure, bool required) {
    if (value.isNull() && !required) return AddressProblem::None;
    if (!value.isString()) return AddressProblem::NotText;
    const auto text = value.toString();
    if (text.isEmpty()) return required ? AddressProblem::Missing : AddressProblem::None;
    const QUrl url(text, QUrl::StrictMode);
    if (text.size() > 2048 || !url.isValid() || url.host().isEmpty() || !QStringList{"http", "https"}.contains(url.scheme()) || !url.userInfo().isEmpty() ||
        url.hasQuery() || url.hasFragment() || !controlFree(text))
        return AddressProblem::Shape;
    if (!http::transportAllowed(url, allowInsecure)) return AddressProblem::PlainHttp;
    return AddressProblem::None;
}
// The settings error for an address problem; `link` when it is the Link address.
QString addressMessage(AddressProblem problem, const QString& label, bool link) {
    switch (problem) {
    case AddressProblem::None: break;
    case AddressProblem::NotText:
        return link ? putgd::strings::storage::dav_common::settings_link_not_text(label)
                    : putgd::strings::storage::dav_common::settings_address_not_text(label);
    case AddressProblem::Missing:
        return link ? putgd::strings::storage::dav_common::settings_link_missing(label)
                    : putgd::strings::storage::dav_common::settings_address_missing(label);
    case AddressProblem::Shape:
        return link ? putgd::strings::storage::dav_common::settings_link_shape(label)
                    : putgd::strings::storage::dav_common::settings_address_shape(label);
    case AddressProblem::PlainHttp:
        return link ? putgd::strings::storage::dav_common::settings_link_plain_http(label)
                    : putgd::strings::storage::dav_common::settings_address_plain_http(label);
    }
    return {};
}
}
QString nextcloudServer(const QString& typed) {
    auto url = parsed(typed);
    if (!url.isValid()) return {};
    // Only the routes a pasted link ends with go: /index.php/…, /remote.php/…, /apps/files…,
    // /s/<token>… and /f/<id>. An install path such as /apps/cloud stays.
    auto path = url.path();
    static const QRegularExpression tail("/(index\\.php|remote\\.php|apps/files|s/[^/]+|f/[0-9]+)(/.*)?$|/+$");
    for (int guard = 0; guard < 8; ++guard) {
        const auto match = tail.match(path);
        if (!match.hasMatch()) break;
        path = path.left(match.capturedStart());
    }
    url.setPath(path);
    auto text = url.toString(QUrl::FullyEncoded);
    while (text.endsWith('/')) text.chop(1);
    return text;
}
QString collectionAddress(const QString& typed) {
    auto url = parsed(typed);
    if (!url.isValid()) return {};
    auto text = url.toString(QUrl::FullyEncoded);
    if (!text.endsWith('/')) text += '/';
    return text;
}
QString cleanFolder(const QString& folder) {
    QStringList kept;
    for (const auto& segment : folder.split('/', Qt::SkipEmptyParts)) {
        const auto trimmed = segment.trimmed();
        if (trimmed.isEmpty() || trimmed == "." || trimmed == "..") continue;
        kept.append(trimmed);
    }
    return kept.join('/');
}
QString encodePath(const QString& path) { return QString::fromLatin1(QUrl::toPercentEncoding(path, "/")); }
Error validateSettings(const QString& provider, const QJsonObject& s) {
    const auto label = provider == nextcloudId ? QStringLiteral("Nextcloud") : QStringLiteral("WebDAV");
    // details.field names the setting, so Settings shows the message beside it and saves the rest.
    QString field;
    const auto bad = [&](const QString& message) {
        Error e{"webdav_settings_invalid", message, {}};
        if (!field.isEmpty()) e.details["field"] = field;
        return e;
    };
    if (QStringList(s.keys()) != QStringList(defaults(provider).keys())) return bad(putgd::strings::storage::dav_common::settings_fields(label));
    field = "allowInsecureHttp";
    if (!s["allowInsecureHttp"].isBool()) return bad(putgd::strings::storage::dav_common::settings_allow_insecure(label));
    const bool insecure = s["allowInsecureHttp"].toBool();
    if (provider == nextcloudId) {
        // Empty until the user enters one: a new destination saves before it is set up.
        field = "server";
        if (const auto problem = addressProblem(s["server"], insecure, false); problem != AddressProblem::None) return bad(addressMessage(problem, label, false));
        const auto server = s["server"].toString();
        if (!server.isEmpty() && (server.endsWith('/') || nextcloudServer(server) != server))
            return bad(putgd::strings::storage::dav_common::settings_server_base(label));
        field = "folder";
        const auto folder = s["folder"].toString();
        if (!s["folder"].isString() || folder.size() > maximumFolderChars || cleanFolder(folder) != folder || !controlFree(folder) || folder.contains('\\'))
            return bad(putgd::strings::storage::dav_common::settings_folder(label));
        field = "accountName";
        if (!s["accountName"].isString() || s["accountName"].toString().size() > 256 || !controlFree(s["accountName"].toString()))
            return bad(putgd::strings::storage::dav_common::settings_account_name(label));
        return {};
    }
    field = "address";
    if (const auto problem = addressProblem(s["address"], insecure, false); problem != AddressProblem::None) return bad(addressMessage(problem, label, false));
    if (!s["address"].toString().isEmpty() && !s["address"].toString().endsWith('/')) return bad(putgd::strings::storage::dav_common::settings_address_slash(label));
    field = "linkBase";
    if (const auto problem = addressProblem(s["linkBase"], insecure, false); problem != AddressProblem::None) return bad(addressMessage(problem, label, true));
    if (s["linkBase"].isString() && s["linkBase"].toString().isEmpty()) return bad(putgd::strings::storage::dav_common::settings_link_empty(label));
    return {};
}
QUrl folderUrl(const QJsonObject& settings, const QString& provider, const QString& userId) {
    if (provider == webdavId) return QUrl(settings["address"].toString(), QUrl::StrictMode);
    auto base = settings["server"].toString() + "/remote.php/dav/files/" + QString::fromLatin1(QUrl::toPercentEncoding(userId)) + "/";
    const auto folder = settings["folder"].toString();
    if (!folder.isEmpty()) base += encodePath(folder) + "/";
    return QUrl(base, QUrl::StrictMode);
}
QUrl fileUrl(const QJsonObject& settings, const QString& provider, const QString& userId, const QString& name) {
    return QUrl(folderUrl(settings, provider, userId).toString(QUrl::FullyEncoded) + QString::fromLatin1(QUrl::toPercentEncoding(name)), QUrl::StrictMode);
}
QString webdavLink(const QJsonObject& settings, const QString& name) {
    auto base = settings["linkBase"].isString() ? settings["linkBase"].toString() : settings["address"].toString();
    if (!base.endsWith('/')) base += '/';
    return base + QString::fromLatin1(QUrl::toPercentEncoding(name));
}
QString sharePage(const QString& server, const QString& token) { return server + "/s/" + token; }
QString shareDownload(const QString& server, const QString& token) { return sharePage(server, token) + "/download"; }
QString shareToken(const QString& link) {
    static const QRegularExpression token("/s/([A-Za-z0-9]+)/?$");
    const auto match = token.match(QUrl(link).path());
    return match.hasMatch() ? match.captured(1) : QString();
}
QString redactShareTokens(const QString& text) {
    // The whole segment after /s/, whatever its length or characters: it is the link's secret.
    // A lookbehind, so overlapping segments ("/s/s/TOKEN") are each replaced in one pass.
    static const QRegularExpression token("(?<=/s/)(?!…)[^\\s/?#\"'<>]+");
    auto out = text;
    return out.replace(token, QStringLiteral("…"));
}
QJsonValue redactShareTokensIn(const QJsonValue& value) {
    // Only the fields that hold a share link: a DAV target or an object's identity stays as it is.
    static const QStringList linkFields{"directUrl", "link", "url", "shareUrl"};
    if (value.isArray()) {
        QJsonArray out;
        for (const auto& item : value.toArray()) out.append(redactShareTokensIn(item));
        return out;
    }
    if (value.isObject()) {
        QJsonObject out;
        const auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            out[it.key()] = linkFields.contains(it.key()) && it.value().isString() ? QJsonValue(redactShareTokens(it.value().toString())) : redactShareTokensIn(it.value());
        return out;
    }
    return value;
}
QString canonicalUrl(const QUrl& url) {
    if (!url.isValid() || url.host().isEmpty()) return {};
    const auto scheme = url.scheme().toLower();
    auto host = url.host().toLower();
    if (host.contains(':')) host = "[" + host + "]";
    const int port = url.port(scheme == "https" ? 443 : 80);
    return scheme + "://" + host + ":" + QString::number(port) + url.path(QUrl::FullyEncoded);
}
QString bindingBase(const QJsonObject& settings, const QString& provider) {
    // The origin: scheme, host and port. Another folder on the same server keeps its credentials.
    auto url = QUrl(provider == nextcloudId ? settings["server"].toString() + "/" : settings["address"].toString(), QUrl::StrictMode);
    url.setPath("/");
    return canonicalUrl(url);
}
QString binding(const QJsonObject& settings, const QString& provider, const QString& userId) {
    QJsonObject value{{"v", 1}, {"base", bindingBase(settings, provider)}};
    if (!userId.isEmpty()) value["userId"] = userId;
    return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
}
QJsonObject parseBinding(const QString& stored) {
    const auto value = QJsonDocument::fromJson(stored.toUtf8()).object();
    return value["v"].toInt() == 1 && value["base"].isString() ? value : QJsonObject{};
}
bool sameOrigin(const QUrl& a, const QUrl& b) {
    const auto port = [](const QUrl& url) { return url.port(url.scheme() == "https" ? 443 : 80); };
    return a.scheme() == b.scheme() && a.host().compare(b.host(), Qt::CaseInsensitive) == 0 && port(a) == port(b);
}
bool loginPageAllowed(const QUrl& given, const QString& server, bool allowInsecure) {
    // Dot segments resolved first: /nc/../other is not below /nc/.
    const auto page = given.adjusted(QUrl::NormalizePathSegments);
    const QUrl base(server + "/", QUrl::StrictMode);
    if (!page.isValid() || !page.userInfo().isEmpty() || !sameOrigin(page, base) || !http::transportAllowed(page, allowInsecure)) return false;
    const auto path = page.path(QUrl::FullyDecoded);
    return path.startsWith(base.path()) && !path.contains("/../") && !path.endsWith("/..");
}
bool strongETag(const QString& etag) {
    // \z, not $: $ also matches before a final newline.
    static const QRegularExpression strong(QStringLiteral("^\"[\\x{21}\\x{23}-\\x{7e}\\x{80}-\\x{ff}]*\"\\z"));
    return strong.match(etag).hasMatch();
}
QString originOnly(const QString& address) {
    const QUrl url(address);
    if (!url.isValid() || url.host().isEmpty()) return address.isEmpty() ? address : QStringLiteral("<address>");
    return url.scheme() + "://" + url.host();
}
bool plainHttpAddress(const QString& typed) {
    const QUrl url(typed.trimmed());
    return url.scheme() == "http" && !http::loopbackHost(url.host());
}
QString signedInText(const QJsonObject& settings) {
    const auto name = settings["accountName"].toString();
    return name.isEmpty() ? putgd::strings::storage::dav_common::signed_out() : putgd::strings::storage::dav_common::signed_in_as(name);
}
}
