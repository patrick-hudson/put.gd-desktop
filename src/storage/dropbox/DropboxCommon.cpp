#include "DropboxCommon.h"
#include "DropboxBuiltInNamespace.h"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>
#include "putgd/strings/storage.h"

namespace putgd::dropbox {
namespace {
bool loopbackHost(const QString& host) {
    return host == QLatin1String("127.0.0.1") || host == QLatin1String("::1") || host == QLatin1String("localhost");
}

bool allowedApiUrl(const QJsonValue& value) {
    if (!value.isString()) return false;
    const QUrl url(value.toString(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return false;
    const auto path = url.path();
    if (!path.isEmpty() && path != QLatin1String("/")) return false;
    if (url.scheme() == QLatin1String("https")) {
        return url.host().compare(QLatin1String("api.dropboxapi.com"), Qt::CaseInsensitive) == 0 &&
               (url.port() == -1 || url.port() == 443);
    }
    return url.scheme() == QLatin1String("http") && loopbackHost(url.host());
}

bool integer(const QJsonValue& value, double low, double high) {
    const auto number = value.toDouble(-1);
    return value.isDouble() && number >= low && number <= high && number == double(qint64(number));
}

bool hasControlChars(const QString& text) {
    for (const QChar c : text) {
        if (c.unicode() < 0x20 || c.unicode() == 0x7f) return true;
    }
    return false;
}

QString stripQueryFragment(const QString& raw) {
    QUrl url(raw, QUrl::StrictMode);
    if (!url.isValid() || url.scheme().isEmpty()) return raw;
    if (!url.hasQuery() && !url.hasFragment()) return raw;
    url.setQuery(QString());
    url.setFragment(QString());
    return url.toString(QUrl::FullyEncoded);
}
}

bool hasBuiltInOAuthClient() {
#if defined(PUTGD_DROPBOX_HAS_BUILTIN_OAUTH) && PUTGD_DROPBOX_HAS_BUILTIN_OAUTH
    return true;
#else
    return false;
#endif
}

QString builtInAppNamespace() {
#if defined(PUTGD_DROPBOX_HAS_BUILTIN_OAUTH) && PUTGD_DROPBOX_HAS_BUILTIN_OAUTH
    return QStringLiteral(PUTGD_DROPBOX_BUILTIN_APP_NAMESPACE);
#else
    return {};
#endif
}

QJsonObject defaults() {
    return {{"apiUrl", defaultApiUrl},
            {"accountId", QStringLiteral("")},
            {"accountName", QStringLiteral("")},
            {"folderPath", QStringLiteral("")},
            {"folderName", QStringLiteral("")},
            {"shareByDefault", true},
            {"connectTimeoutMs", 10000},
            {"requestTimeoutMs", 600000}};
}

bool isLoopbackUrl(const QString& urlText) {
    const QUrl url(urlText, QUrl::StrictMode);
    return url.isValid() && url.scheme() == QLatin1String("http") && loopbackHost(url.host());
}

QString canonicalApiUrl(const QJsonObject& settings) {
    QUrl url(settings["apiUrl"].toString(defaultApiUrl), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()) return defaultApiUrl;
    url.setScheme(url.scheme().toLower());
    url.setHost(url.host().toLower());
    if ((url.scheme() == QLatin1String("https") && url.port() == 443) ||
        (url.scheme() == QLatin1String("http") && url.port() == 80)) {
        url.setPort(-1);
    }
    url.setPath(QString());
    url.setQuery(QString());
    url.setFragment(QString());
    return url.toString(QUrl::FullyEncoded);
}

QString contentApiBase(const QJsonObject& settings) {
    const QString api = canonicalApiUrl(settings);
    return isLoopbackUrl(api) ? api : defaultContentUrl;
}

QString authUriFor(const QJsonObject& settings) {
    const QString api = canonicalApiUrl(settings);
    return isLoopbackUrl(api) ? (api + QStringLiteral("/oauth2/authorize")) : defaultAuthUri;
}

QString tokenUriFor(const QJsonObject& settings) {
    const QString api = canonicalApiUrl(settings);
    return isLoopbackUrl(api) ? (api + QStringLiteral("/oauth2/token")) : defaultTokenUri;
}

QString revokeUriFor(const QJsonObject& settings) {
    const QString api = canonicalApiUrl(settings);
    return isLoopbackUrl(api) ? (api + QStringLiteral("/2/auth/token/revoke")) : defaultRevokeUri;
}

bool validAppKey(const QString& appKey) {
    if (appKey.isEmpty() || appKey.size() > 128) return false;
    static const QRegularExpression pattern(QStringLiteral("\\A[A-Za-z0-9._-]{1,128}\\z"));
    return pattern.match(appKey).hasMatch();
}

bool validAccountId(const QString& id) {
    if (id.isEmpty() || id.size() > 256) return false;
    static const QRegularExpression pattern(QStringLiteral("\\A[A-Za-z0-9:._@+-]{1,256}\\z"));
    return pattern.match(id).hasMatch();
}

bool validFileName(const QString& name) {
    const auto bytes = name.toUtf8();
    if (bytes.isEmpty() || bytes.size() > maximumNameBytes) return false;
    if (name == QLatin1String(".") || name == QLatin1String("..")) return false;
    if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) return false;
    return !hasControlChars(name);
}

bool validFolderPath(const QString& path) {
    if (path.isEmpty()) return true; // App folder root (/Apps/put.gd)
    if (!path.startsWith(QLatin1Char('/')) || path.endsWith(QLatin1Char('/'))) return false;
    if (path.toUtf8().size() > maximumFolderPathBytes) return false;
    if (path.contains(QLatin1Char('\\')) || hasControlChars(path)) return false;
    const QStringList segments = path.mid(1).split(QLatin1Char('/'), Qt::KeepEmptyParts);
    if (segments.isEmpty()) return false;
    for (const auto& segment : segments) {
        if (!validFileName(segment)) return false;
    }
    return true;
}

QString joinDropboxPath(const QString& folderPath, const QString& fileName) {
    return folderPath.isEmpty() ? (QStringLiteral("/") + fileName) : (folderPath + QLatin1Char('/') + fileName);
}

Error validateSettings(const QJsonObject& s) {
    const auto bad = [](const QString& message, const QString& field = {}) {
        QJsonObject details;
        if (!field.isEmpty()) details["field"] = field;
        return Error{QStringLiteral("dropbox_settings_invalid"), message, details};
    };
    const auto service = putgd::strings::storage::brand::dropbox();
    const auto requiredKeys = defaults().keys();
    for (const auto& key : requiredKeys) {
        if (!s.contains(key)) return bad(putgd::strings::storage::common::settings_missing_fields(service));
    }
    for (auto it = s.constBegin(); it != s.constEnd(); ++it) {
        if (!requiredKeys.contains(it.key())) return bad(putgd::strings::storage::common::settings_missing_fields(service));
    }
    if (!allowedApiUrl(s["apiUrl"]))
        return bad(putgd::strings::storage::dropbox_common::settings_api_url(service), QStringLiteral("apiUrl"));
    if (!s["accountId"].isString())
        return bad(putgd::strings::storage::common::settings_account_id_type(service), QStringLiteral("accountId"));
    const auto accountId = s["accountId"].toString();
    if (!accountId.isEmpty() && !validAccountId(accountId))
        return bad(putgd::strings::storage::common::settings_account_id_chars(service), QStringLiteral("accountId"));
    if (!s["accountName"].isString() || s["accountName"].toString().toUtf8().size() > 256 || hasControlChars(s["accountName"].toString()))
        return bad(putgd::strings::storage::common::settings_account_name(service), QStringLiteral("accountName"));
    if (!s["folderPath"].isString() || !validFolderPath(s["folderPath"].toString()))
        return bad(putgd::strings::storage::dropbox_common::settings_folder_path(service), QStringLiteral("folderPath"));
    if (!s["folderName"].isString() || s["folderName"].toString().toUtf8().size() > maximumNameBytes || hasControlChars(s["folderName"].toString()))
        return bad(putgd::strings::storage::common::settings_folder_name(service), QStringLiteral("folderName"));
    if (!s["shareByDefault"].isBool())
        return bad(putgd::strings::storage::common::settings_share_default(service), QStringLiteral("shareByDefault"));
    if (!integer(s["connectTimeoutMs"], 1000, 120000) || !integer(s["requestTimeoutMs"], 1000, 3600000))
        return bad(putgd::strings::storage::common::settings_timeouts(service));
    return {};
}

QJsonObject diagnosticSettings(const QJsonObject& settings) {
    const auto folderPath = settings["folderPath"].toString();
    return {{"accountSet", !settings["accountId"].toString().isEmpty() || !settings["accountName"].toString().isEmpty()},
            {"isAppFolderRoot", folderPath.isEmpty()},
            {"subfolderSet", !folderPath.isEmpty()},
            {"shareByDefault", settings["shareByDefault"].toBool(true)},
            {"customApiUrl", canonicalApiUrl(settings) != defaultApiUrl},
            {"builtInOAuthClient", hasBuiltInOAuthClient()},
            {"connectTimeoutMs", settings["connectTimeoutMs"]},
            {"requestTimeoutMs", settings["requestTimeoutMs"]}};
}

QByteArray encodeDropboxApiArg(const QJsonObject& obj) {
    const QString json = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    QByteArray out;
    out.reserve(json.size() + 16);
    static constexpr char hex[] = "0123456789abcdef";
    for (const QChar c : json) {
        const ushort u = c.unicode();
        if (u >= 0x20 && u <= 0x7e) {
            out.append(char(u));
        } else {
            out.append("\\u");
            out.append(hex[(u >> 12) & 0xf]);
            out.append(hex[(u >> 8) & 0xf]);
            out.append(hex[(u >> 4) & 0xf]);
            out.append(hex[u & 0xf]);
        }
    }
    return out;
}

QString computePkceChallengeS256(const QString& verifier) {
    const QByteArray digest = QCryptographicHash::hash(verifier.toLatin1(), QCryptographicHash::Sha256);
    return QString::fromLatin1(digest.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QByteArray computeContentHash(QByteArrayView data) {
    QCryptographicHash overall(QCryptographicHash::Sha256);
    qsizetype offset = 0;
    while (offset < data.size()) {
        const qsizetype len = qMin<qsizetype>(contentHashBlockBytes, data.size() - offset);
        const QByteArray blockDigest = QCryptographicHash::hash(data.sliced(offset, len), QCryptographicHash::Sha256);
        overall.addData(blockDigest);
        offset += len;
    }
    return overall.result().toHex().toLower();
}

QString appNamespaceHash(const QString& appKey) {
    const QString trimmed = appKey.trimmed();
    if (trimmed.isEmpty()) return {};
    const QByteArray digest =
        QCryptographicHash::hash(QByteArray("putgd-dropbox-app:") + trimmed.toUtf8(), QCryptographicHash::Sha256)
            .toHex()
            .toLower();
    return QStringLiteral("sha256:") + QString::fromLatin1(digest.left(32));
}

bool scopeSatisfiesRequired(const QString& scopeText) {
    const QStringList granted = scopeText.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    for (const auto& req : requiredScopes()) {
        if (!granted.contains(req)) return false;
    }
    return true;
}

bool authUrlAllowed(const QUrl& url, const QJsonObject& settings) {
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment()) return false;
    QUrl base = url;
    base.setQuery(QString());
    const QUrl expected(authUriFor(settings), QUrl::StrictMode);
    if (!expected.isValid()) return false;
    if (base.scheme().compare(expected.scheme(), Qt::CaseInsensitive) != 0 ||
        base.host().compare(expected.host(), Qt::CaseInsensitive) != 0 ||
        base.path() != expected.path()) {
        return false;
    }
    const int expectedPort = expected.port(expected.scheme() == QLatin1String("https") ? 443 : 80);
    const int actualPort = base.port(base.scheme() == QLatin1String("https") ? 443 : 80);
    if (actualPort != expectedPort) return false;

    const QUrlQuery query(url);
    const QUrl redirect(query.queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded), QUrl::StrictMode);
    if (!redirect.isValid() || redirect.scheme() != QLatin1String("http") ||
        redirect.host() != QLatin1String("127.0.0.1") ||
        redirect.port() < redirectPortMin || redirect.port() > redirectPortMax ||
        redirect.path() != QLatin1String("/callback") || !redirect.userInfo().isEmpty() ||
        redirect.hasQuery() || redirect.hasFragment()) {
        return false;
    }
    if (query.queryItemValue(QStringLiteral("response_type"), QUrl::FullyDecoded) != QLatin1String("code")) return false;
    if (query.queryItemValue(QStringLiteral("token_access_type"), QUrl::FullyDecoded) != QLatin1String("offline")) return false;
    if (query.queryItemValue(QStringLiteral("scope"), QUrl::FullyDecoded) != oauthScope) return false;
    if (query.queryItemValue(QStringLiteral("code_challenge_method"), QUrl::FullyDecoded) != QLatin1String("S256")) return false;
    const QString clientId = query.queryItemValue(QStringLiteral("client_id"), QUrl::FullyDecoded);
    return validAppKey(clientId) &&
           !query.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded).isEmpty() &&
           !query.queryItemValue(QStringLiteral("code_challenge"), QUrl::FullyDecoded).isEmpty();
}

std::optional<OAuthSession> parseOAuthSessionJson(const QString& jsonText, bool allowPartial) {
    if (jsonText.trimmed().isEmpty()) return std::nullopt;
    QJsonParseError parse;
    const auto doc = QJsonDocument::fromJson(jsonText.toUtf8(), &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) return std::nullopt;
    const auto obj = doc.object();
    OAuthSession out;
    out.refreshToken = obj["refreshToken"].toString();
    out.accessToken = obj["accessToken"].toString();
    out.expiresAt = qint64(obj["expiresAt"].toDouble(0));
    out.appKey = obj["appKey"].toString();
    out.tokenUri = obj["tokenUri"].toString();
    out.revokeUri = obj["revokeUri"].toString();
    out.accountId = obj["accountId"].toString();
    out.accountEmail = obj["accountEmail"].toString();
    out.accountName = obj["accountName"].toString();
    out.apiOrigin = obj["apiOrigin"].toString();
    const bool hasToken = allowPartial ? (!out.refreshToken.isEmpty() || !out.accessToken.isEmpty())
                                       : !out.refreshToken.isEmpty();
    if (!hasToken || !validAppKey(out.appKey) || out.tokenUri.isEmpty() ||
        (!allowPartial && !validAccountId(out.accountId)) ||
        (allowPartial && !out.accountId.isEmpty() && !validAccountId(out.accountId)) ||
        out.apiOrigin.isEmpty()) {
        return std::nullopt;
    }
    return out;
}

QString serializeOAuthSession(const OAuthSession& session) {
    const QJsonObject obj{
        {"schemaVersion", 1},
        {"refreshToken", session.refreshToken},
        {"accessToken", session.accessToken},
        {"expiresAt", double(session.expiresAt)},
        {"appKey", session.appKey},
        {"tokenUri", session.tokenUri},
        {"revokeUri", session.revokeUri},
        {"accountId", session.accountId},
        {"accountEmail", session.accountEmail},
        {"accountName", session.accountName},
        {"apiOrigin", session.apiOrigin}};
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

Error namedCredentials(const QJsonObject& profile, const QMap<QString, QString>& values, QStringList* names) {
    if (profile["provider"].toString() != providerId)
        return {QStringLiteral("credential_invalid"), putgd::strings::storage::dropbox_common::not_a_dropbox_destination(), {}};
    if (names) *names = {appKeyKey(), oauthSessionKey()};
    if (values.isEmpty()) return {};
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (it.key() != appKeyKey())
            return {QStringLiteral("credential_invalid"), putgd::strings::storage::dropbox_common::only_the_dropbox_app_key(), {}};
        const QString trimmed = it.value().trimmed();
        if (trimmed.isEmpty()) continue; // Empty clears custom App key override.
        if (!validAppKey(trimmed)) {
            return {QStringLiteral("credential_invalid"),
                    putgd::strings::storage::dropbox::enter_a_valid_dropbox_app(), {}};
        }
    }
    return {};
}

QJsonValue redactSensitiveTestFields(const QJsonValue& value) {
    if (value.isArray()) {
        QJsonArray out;
        for (const auto& item : value.toArray()) out.append(redactSensitiveTestFields(item));
        return out;
    }
    if (!value.isObject()) return value;
    QJsonObject out;
    const auto obj = value.toObject();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if ((it.key() == QLatin1String("shareUrl") || it.key() == QLatin1String("directUrl")) && it.value().isString()) {
            out[it.key()] = stripQueryFragment(it.value().toString());
        } else if ((it.key() == QLatin1String("accessToken") || it.key() == QLatin1String("refreshToken") ||
                    it.key() == QLatin1String("appKey") || it.key() == QLatin1String("oauthSessionJson") ||
                    it.key() == QLatin1String("sessionId")) &&
                   it.value().isString()) {
            continue;
        } else {
            out[it.key()] = redactSensitiveTestFields(it.value());
        }
    }
    return out;
}
}
