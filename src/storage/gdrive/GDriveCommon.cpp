#include "GDriveCommon.h"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>
#include "putgd/strings/storage.h"

namespace putgd::gdrive {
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
        return url.host().compare(QLatin1String("www.googleapis.com"), Qt::CaseInsensitive) == 0 &&
               (url.port() == -1 || url.port() == 443);
    }
    return url.scheme() == QLatin1String("http") && loopbackHost(url.host());
}

bool allowedGoogleEndpoint(const QString& uri, const QStringList& officialHttpsUrls, bool allowLoopback) {
    const QUrl url(uri, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return false;
    if (url.scheme() == QLatin1String("https")) {
        if (url.port() != -1 && url.port() != 443) return false;
        QUrl normalized = url;
        normalized.setScheme(QStringLiteral("https"));
        normalized.setHost(normalized.host().toLower());
        normalized.setPort(-1);
        const auto text = normalized.toString(QUrl::NormalizePathSegments);
        return officialHttpsUrls.contains(text);
    }
    return allowLoopback && url.scheme() == QLatin1String("http") && loopbackHost(url.host());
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
#if defined(PUTGD_GDRIVE_HAS_BUILTIN_OAUTH) && PUTGD_GDRIVE_HAS_BUILTIN_OAUTH
    return true;
#else
    return false;
#endif
}

QJsonObject defaults() {
    return {{"apiUrl", defaultApiUrl},
            {"accountId", QStringLiteral("")},
            {"accountName", QStringLiteral("")},
            {"folderId", QStringLiteral("")},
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

bool validFolderId(const QString& id) {
    if (id.isEmpty() || id.size() > 256) return false;
    if (id == rootFolderId) return true;
    static const QRegularExpression pattern(QStringLiteral("\\A[A-Za-z0-9_-]{1,256}\\z"));
    return pattern.match(id).hasMatch();
}

bool validAccountId(const QString& id) {
    if (id.isEmpty() || id.size() > 256) return false;
    static const QRegularExpression pattern(QStringLiteral("\\A[A-Za-z0-9._@+-]{1,256}\\z"));
    return pattern.match(id).hasMatch();
}

bool validFileName(const QString& name) {
    const auto bytes = name.toUtf8();
    if (bytes.isEmpty() || bytes.size() > maximumNameBytes) return false;
    if (name == QLatin1String(".") || name == QLatin1String("..")) return false;
    if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) return false;
    return !hasControlChars(name);
}

Error validateSettings(const QJsonObject& s) {
    const auto bad = [](const QString& message, const QString& field = {}) {
        QJsonObject details;
        if (!field.isEmpty()) details["field"] = field;
        return Error{QStringLiteral("gdrive_settings_invalid"), message, details};
    };
    const auto service = putgd::strings::storage::brand::google_drive();
    const auto requiredKeys = defaults().keys();
    for (const auto& key : requiredKeys) {
        if (!s.contains(key)) return bad(putgd::strings::storage::common::settings_missing_fields(service));
    }
    for (auto it = s.constBegin(); it != s.constEnd(); ++it) {
        if (!requiredKeys.contains(it.key())) return bad(putgd::strings::storage::common::settings_missing_fields(service));
    }
    if (!allowedApiUrl(s["apiUrl"]))
        return bad(putgd::strings::storage::gdrive_common::settings_api_url(service), QStringLiteral("apiUrl"));
    if (!s["accountId"].isString())
        return bad(putgd::strings::storage::common::settings_account_id_type(service), QStringLiteral("accountId"));
    const auto accountId = s["accountId"].toString();
    if (!accountId.isEmpty() && !validAccountId(accountId))
        return bad(putgd::strings::storage::common::settings_account_id_chars(service), QStringLiteral("accountId"));
    if (!s["accountName"].isString() || s["accountName"].toString().toUtf8().size() > 256 || hasControlChars(s["accountName"].toString()))
        return bad(putgd::strings::storage::common::settings_account_name(service), QStringLiteral("accountName"));
    if (!s["folderId"].isString())
        return bad(putgd::strings::storage::gdrive_common::settings_folder_id_type(service), QStringLiteral("folderId"));
    const auto folderId = s["folderId"].toString();
    if (!folderId.isEmpty() && !validFolderId(folderId))
        return bad(putgd::strings::storage::gdrive_common::settings_folder_id_chars(service), QStringLiteral("folderId"));
    if (!s["folderName"].isString() || s["folderName"].toString().toUtf8().size() > maximumNameBytes || hasControlChars(s["folderName"].toString()))
        return bad(putgd::strings::storage::common::settings_folder_name(service), QStringLiteral("folderName"));
    if (!s["shareByDefault"].isBool())
        return bad(putgd::strings::storage::common::settings_share_default(service), QStringLiteral("shareByDefault"));
    if (!integer(s["connectTimeoutMs"], 1000, 120000) || !integer(s["requestTimeoutMs"], 1000, 3600000))
        return bad(putgd::strings::storage::common::settings_timeouts(service));
    return {};
}

QJsonObject diagnosticSettings(const QJsonObject& settings) {
    const auto folderId = settings["folderId"].toString();
    return {{"accountSet", !settings["accountId"].toString().isEmpty() || !settings["accountName"].toString().isEmpty()},
            {"folderSet", !folderId.isEmpty()},
            {"isRootFolder", folderId == rootFolderId},
            {"shareByDefault", settings["shareByDefault"].toBool(true)},
            {"customApiUrl", canonicalApiUrl(settings) != defaultApiUrl},
            {"builtInOAuthClient", hasBuiltInOAuthClient()},
            {"connectTimeoutMs", settings["connectTimeoutMs"]},
            {"requestTimeoutMs", settings["requestTimeoutMs"]}};
}

QString escapeQueryString(const QString& text) {
    QString out;
    out.reserve(text.size() + 8);
    for (const QChar c : text) {
        if (c == QLatin1Char('\\') || c == QLatin1Char('\'')) out.append(QLatin1Char('\\'));
        out.append(c);
    }
    return out;
}

QString computePkceChallengeS256(const QString& verifier) {
    const QByteArray digest = QCryptographicHash::hash(verifier.toLatin1(), QCryptographicHash::Sha256);
    return QString::fromLatin1(digest.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

std::optional<OAuthClient> parseOAuthClientJson(const QString& jsonText, bool allowLoopbackEndpoints, Error* error) {
    const auto fail = [error](const QString& message) -> std::optional<OAuthClient> {
        if (error) *error = {QStringLiteral("credential_invalid"), message, {}};
        return std::nullopt;
    };
    const QByteArray bytes = jsonText.toUtf8();
    if (bytes.trimmed().isEmpty())
        return fail(putgd::strings::storage::gdrive_common::provide_a_google_oauth_desktop());
    if (bytes.size() > maximumClientJsonBytes)
        return fail(putgd::strings::storage::gdrive_common::the_oauth_client_json_file());
    QJsonParseError parse;
    const auto doc = QJsonDocument::fromJson(bytes, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject())
        return fail(putgd::strings::storage::gdrive_common::the_oauth_client_file_must());
    const auto root = doc.object();
    if (!root["installed"].isObject()) {
        if (root["web"].isObject())
            return fail(putgd::strings::storage::gdrive_common::is_a_web_application_oauth());
        if (root["type"].toString() == QLatin1String("service_account"))
            return fail(putgd::strings::storage::gdrive_common::is_a_google_cloud_service());
        return fail(putgd::strings::storage::gdrive_common::the_oauth_client_json_must());
    }
    const auto installed = root["installed"].toObject();
    const auto clientId = installed["client_id"].toString().trimmed();
    if (clientId.isEmpty() || clientId.size() > 512 || hasControlChars(clientId) || clientId.contains(QLatin1Char(' ')))
        return fail(putgd::strings::storage::gdrive_common::the_oauth_client_json_is());
    const auto clientSecret = installed["client_secret"].toString().trimmed();
    if (clientSecret.isEmpty() || clientSecret.size() > 512 || hasControlChars(clientSecret) || clientSecret.contains(QLatin1Char(' ')))
        return fail(putgd::strings::storage::gdrive_common::the_oauth_client_json_is_2());

    const auto authUri = installed["auth_uri"].toString().trimmed().isEmpty()
                             ? defaultAuthUri
                             : installed["auth_uri"].toString().trimmed();
    const auto tokenUri = installed["token_uri"].toString().trimmed().isEmpty()
                              ? defaultTokenUri
                              : installed["token_uri"].toString().trimmed();
    const auto revokeUri = installed["revoke_uri"].toString().trimmed().isEmpty()
                               ? defaultRevokeUri
                               : installed["revoke_uri"].toString().trimmed();

    static const QStringList officialAuthUris{
        QStringLiteral("https://accounts.google.com/o/oauth2/v2/auth"),
        QStringLiteral("https://accounts.google.com/o/oauth2/auth")};
    static const QStringList officialTokenUris{
        QStringLiteral("https://oauth2.googleapis.com/token"),
        QStringLiteral("https://accounts.google.com/o/oauth2/token")};
    static const QStringList officialRevokeUris{
        QStringLiteral("https://oauth2.googleapis.com/revoke"),
        QStringLiteral("https://accounts.google.com/o/oauth2/revoke")};

    if (!allowedGoogleEndpoint(authUri, officialAuthUris, allowLoopbackEndpoints))
        return fail(putgd::strings::storage::gdrive_common::the_oauth_client_json_has());
    if (!allowedGoogleEndpoint(tokenUri, officialTokenUris, allowLoopbackEndpoints))
        return fail(putgd::strings::storage::gdrive_common::the_oauth_client_json_has_2());
    if (!allowedGoogleEndpoint(revokeUri, officialRevokeUris, allowLoopbackEndpoints))
        return fail(putgd::strings::storage::gdrive_common::the_oauth_client_json_has_3());

    // Upgrade legacy v1 auth_uri from Google Cloud Console JSON exports to v2 automatically.
    const QString normalizedAuth = authUri == QLatin1String("https://accounts.google.com/o/oauth2/auth")
                                       ? defaultAuthUri
                                       : authUri;
    return OAuthClient{clientId, clientSecret, normalizedAuth, tokenUri, revokeUri};
}

bool authUrlAllowed(const QUrl& url, const QJsonObject& settings) {
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment()) return false;
    const bool allowLoopback = isLoopbackUrl(settings["apiUrl"].toString());
    QUrl base = url;
    base.setQuery(QString());
    static const QStringList officialAuthUris{
        QStringLiteral("https://accounts.google.com/o/oauth2/v2/auth"),
        QStringLiteral("https://accounts.google.com/o/oauth2/auth")};
    if (!allowedGoogleEndpoint(base.toString(QUrl::FullyEncoded), officialAuthUris, allowLoopback)) return false;

    const QUrlQuery query(url);
    const QUrl redirect(query.queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded), QUrl::StrictMode);
    if (!redirect.isValid() || redirect.scheme() != QLatin1String("http") ||
        redirect.host() != QLatin1String("127.0.0.1") || redirect.port() <= 0 ||
        redirect.path() != QLatin1String("/callback") || !redirect.userInfo().isEmpty() ||
        redirect.hasQuery() || redirect.hasFragment()) {
        return false;
    }
    if (query.queryItemValue(QStringLiteral("response_type"), QUrl::FullyDecoded) != QLatin1String("code")) return false;
    if (query.queryItemValue(QStringLiteral("scope"), QUrl::FullyDecoded) != driveFileScope) return false;
    if (query.queryItemValue(QStringLiteral("code_challenge_method"), QUrl::FullyDecoded) != QLatin1String("S256")) return false;
    return !query.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded).isEmpty() &&
           !query.queryItemValue(QStringLiteral("code_challenge"), QUrl::FullyDecoded).isEmpty();
}

bool validUploadUri(const QString& uri, const QJsonObject& settings) {
    const QUrl url(uri, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment()) return false;
    const QUrl api(canonicalApiUrl(settings), QUrl::StrictMode);
    if (url.scheme() == QLatin1String("https")) {
        return api.scheme() == QLatin1String("https") &&
               url.host().compare(QLatin1String("www.googleapis.com"), Qt::CaseInsensitive) == 0 &&
               (url.port() == -1 || url.port() == 443) &&
               url.path().startsWith(QLatin1String("/upload/drive/v3/"));
    }
    if (url.scheme() == QLatin1String("http") && api.scheme() == QLatin1String("http") && loopbackHost(api.host())) {
        return url.host().compare(api.host(), Qt::CaseInsensitive) == 0 &&
               url.port(80) == api.port(80) &&
               url.path().startsWith(QLatin1String("/upload/drive/v3/"));
    }
    return false;
}

std::optional<OAuthSession> parseOAuthSessionJson(const QString& jsonText) {
    if (jsonText.trimmed().isEmpty()) return std::nullopt;
    QJsonParseError parse;
    const auto doc = QJsonDocument::fromJson(jsonText.toUtf8(), &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) return std::nullopt;
    const auto obj = doc.object();
    OAuthSession out;
    out.refreshToken = obj["refreshToken"].toString();
    out.accessToken = obj["accessToken"].toString();
    out.expiresAt = qint64(obj["expiresAt"].toDouble(0));
    out.clientId = obj["clientId"].toString();
    out.tokenUri = obj["tokenUri"].toString();
    out.revokeUri = obj["revokeUri"].toString();
    out.accountId = obj["accountId"].toString();
    out.accountEmail = obj["accountEmail"].toString();
    out.accountName = obj["accountName"].toString();
    out.apiOrigin = obj["apiOrigin"].toString();
    if (out.refreshToken.isEmpty() || out.clientId.isEmpty() || out.tokenUri.isEmpty() ||
        out.accountId.isEmpty() || out.apiOrigin.isEmpty()) {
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
        {"clientId", session.clientId},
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
        return {QStringLiteral("credential_invalid"), putgd::strings::storage::gdrive_common::not_a_google_drive_destination(), {}};
    if (names) *names = {oauthClientKey(), oauthSessionKey()};
    if (values.isEmpty()) return {};
    const bool allowLoopback = isLoopbackUrl(profile["settings"].toObject()["apiUrl"].toString());
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (it.key() != oauthClientKey())
            return {QStringLiteral("credential_invalid"), putgd::strings::storage::gdrive_common::only_the_google_oauth_desktop(), {}};
        if (it.value().trimmed().isEmpty()) continue; // Empty clears custom OAuth client override.
        Error e;
        if (!parseOAuthClientJson(it.value(), allowLoopback, &e)) return e;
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
        if (it.key() == QLatin1String("uploadId") && it.value().isString()) {
            out[it.key()] = stripQueryFragment(it.value().toString());
        } else if ((it.key() == QLatin1String("accessToken") || it.key() == QLatin1String("refreshToken") ||
                    it.key() == QLatin1String("clientSecret") || it.key() == QLatin1String("oauthClientJson") ||
                    it.key() == QLatin1String("oauthSessionJson")) &&
                   it.value().isString()) {
            continue;
        } else {
            out[it.key()] = redactSensitiveTestFields(it.value());
        }
    }
    return out;
}
}
