#include "GcsCommon.h"
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>

namespace putgd::gcs {
namespace {
bool loopbackHost(const QString& host) {
    return host == QLatin1String("127.0.0.1") || host == QLatin1String("::1") || host == QLatin1String("localhost");
}

bool serviceUrl(const QJsonValue& value) {
    if (!value.isString()) return false;
    const QUrl url(value.toString(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return false;
    if (url.scheme() == QLatin1String("https")) return true;
    return url.scheme() == QLatin1String("http") && loopbackHost(url.host());
}

// Authenticated GCS API requests only ever talk to the official GCS origin (or a literal
// loopback HTTP test fixture), preventing OAuth access-token exfiltration to arbitrary hosts.
bool allowedApiUrl(const QJsonValue& value) {
    if (!value.isString()) return false;
    const QUrl url(value.toString(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return false;
    const auto path = url.path();
    if (!path.isEmpty() && path != QLatin1String("/")) return false;
    if (url.scheme() == QLatin1String("https")) {
        return url.host().compare(QLatin1String("storage.googleapis.com"), Qt::CaseInsensitive) == 0 &&
               (url.port() == -1 || url.port() == 443);
    }
    return url.scheme() == QLatin1String("http") && loopbackHost(url.host());
}

bool hasDotSegment(const QString& path) {
    for (const auto& segment : path.split(QLatin1Char('/'))) {
        if (segment == QLatin1String(".") || segment == QLatin1String("..")) return true;
    }
    return false;
}

bool integer(const QJsonValue& value, double low, double high) {
    const auto number = value.toDouble(-1);
    return value.isDouble() && number >= low && number <= high && number == double(qint64(number));
}

bool allowedTokenUri(const QString& uri, bool allowLoopback) {
    const QUrl url(uri, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return false;
    if (url.scheme() == QLatin1String("https")) {
        const auto normalized = url.toString(QUrl::NormalizePathSegments);
        return normalized == QLatin1String("https://oauth2.googleapis.com/token") ||
               normalized == QLatin1String("https://accounts.google.com/o/oauth2/token");
    }
    return allowLoopback && url.scheme() == QLatin1String("http") && loopbackHost(url.host());
}
}

QJsonObject defaults() {
    return {{"apiUrl", QStringLiteral("https://storage.googleapis.com")},
            {"bucket", QStringLiteral("")},
            {"objectPrefix", QStringLiteral("")},
            {"linkMode", QStringLiteral("public")},
            {"linkValidityDays", maximumLinkDays},
            {"publicUrlBase", QJsonValue::Null},
            {"storageClass", QStringLiteral("DEFAULT")},
            {"connectTimeoutMs", 10000},
            {"requestTimeoutMs", 600000}};
}

QStringList storageClasses() {
    return {QStringLiteral("DEFAULT"), QStringLiteral("STANDARD"), QStringLiteral("NEARLINE"),
            QStringLiteral("COLDLINE"), QStringLiteral("ARCHIVE")};
}

QStringList sharedSettingKeys() {
    return {QStringLiteral("bucket"), QStringLiteral("objectPrefix"), QStringLiteral("publicUrlBase"),
            QStringLiteral("connectTimeoutMs"), QStringLiteral("requestTimeoutMs")};
}

bool isLoopbackUrl(const QString& urlText) {
    const QUrl url(urlText, QUrl::StrictMode);
    return url.isValid() && url.scheme() == QLatin1String("http") && loopbackHost(url.host());
}

QString canonicalApiUrl(const QJsonObject& settings) {
    QUrl url(settings["apiUrl"].toString(QStringLiteral("https://storage.googleapis.com")), QUrl::StrictMode);
    if (!url.isValid()) return QStringLiteral("https://storage.googleapis.com");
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

bool validBucketName(const QString& name) {
    const auto bytes = name.toUtf8();
    const bool dotted = name.contains(QLatin1Char('.'));
    if (bytes.size() < 3 || bytes.size() > (dotted ? 222 : 63)) return false;
    static const QRegularExpression allowed(QStringLiteral("\\A[a-z0-9][a-z0-9._-]*[a-z0-9]\\z"));
    if (!allowed.match(name).hasMatch()) return false;
    if (name.contains(QLatin1String("..")) || name.contains(QLatin1String(".-")) || name.contains(QLatin1String("-."))) return false;
    if (name.startsWith(QLatin1String("goog")) || name.contains(QLatin1String("google")) ||
        name.contains(QLatin1String("g00gle")) || name.contains(QLatin1String("g0ogle")) || name.contains(QLatin1String("go0gle")))
        return false;
    static const QRegularExpression ipv4(QStringLiteral("\\A\\d+\\.\\d+\\.\\d+\\.\\d+\\z"));
    if (ipv4.match(name).hasMatch()) return false;
    if (dotted) {
        const auto labels = name.split(QLatin1Char('.'));
        for (const auto& label : labels) {
            if (label.isEmpty() || label.size() > 63) return false;
        }
    }
    return true;
}

Error validateSettings(const QJsonObject& s) {
    const auto bad = [](const QString& what, const QString& field = {}) {
        QJsonObject details;
        if (!field.isEmpty()) details["field"] = field;
        return Error{QStringLiteral("gcs_settings_invalid"), QStringLiteral("Invalid Google Cloud Storage settings: ") + what, details};
    };
    if (QStringList(s.keys()) != QStringList(defaults().keys())) return bad(QStringLiteral("missing or unsupported fields."));
    if (!s["bucket"].isString() || !validBucketName(s["bucket"].toString()))
        return bad(QStringLiteral("enter a valid bucket name (3–63 lowercase letters, digits, hyphens, or underscores; dotted domain names up to 222 characters)."), QStringLiteral("bucket"));
    const auto prefix = s["objectPrefix"].toString();
    static const QRegularExpression control(QStringLiteral("[\\x00-\\x1f\\x7f\\\\]"));
    if (!s["objectPrefix"].isString() || prefix.toUtf8().size() > 900 || prefix.startsWith(QLatin1Char('/')) ||
        prefix.contains(control) || prefix.contains(QLatin1String("//")) ||
        hasDotSegment(prefix) || prefix.startsWith(QLatin1String(".well-known/acme-challenge/")))
        return bad(QStringLiteral("Folder in bucket is too long or has unsupported characters."), QStringLiteral("objectPrefix"));
    if (!allowedApiUrl(s["apiUrl"])) return bad(QStringLiteral("the API address must be https://storage.googleapis.com."), QStringLiteral("apiUrl"));
    const auto mode = s["linkMode"].toString();
    if (mode != QLatin1String("public") && mode != QLatin1String("signed"))
        return bad(QStringLiteral("links are public or signed."), QStringLiteral("linkMode"));
    if (!integer(s["linkValidityDays"], 1, maximumLinkDays))
        return bad(QStringLiteral("Links must last 1 to 7 days."), QStringLiteral("linkValidityDays"));
    if (!s["publicUrlBase"].isNull() && !serviceUrl(s["publicUrlBase"]))
        return bad(QStringLiteral("Link domain must be an HTTPS URL."), QStringLiteral("publicUrlBase"));
    if (!s["storageClass"].isString() || !storageClasses().contains(s["storageClass"].toString()))
        return bad(QStringLiteral("Storage class must be Bucket default, Standard, Nearline, Coldline, or Archive."), QStringLiteral("storageClass"));
    if (!integer(s["connectTimeoutMs"], 1000, 120000) || !integer(s["requestTimeoutMs"], 1000, 3600000))
        return bad(QStringLiteral("Timeouts must be within their limits, with millisecond precision."));
    return {};
}

QJsonObject diagnosticSettings(const QJsonObject& settings) {
    return {{"bucketSet", !settings["bucket"].toString().isEmpty()},
            {"objectPrefixSet", !settings["objectPrefix"].toString().isEmpty()},
            {"linkMode", settings["linkMode"]},
            {"linkValidityDays", settings["linkValidityDays"]},
            {"publicUrlBaseSet", settings["publicUrlBase"].isString() && !settings["publicUrlBase"].toString().isEmpty()},
            {"storageClass", settings["storageClass"]},
            {"customApiUrl", canonicalApiUrl(settings) != QLatin1String("https://storage.googleapis.com")},
            {"connectTimeoutMs", settings["connectTimeoutMs"]},
            {"requestTimeoutMs", settings["requestTimeoutMs"]}};
}

QString objectName(const QJsonObject& settings, const QString& candidate) {
    auto prefix = settings["objectPrefix"].toString();
    if (!prefix.isEmpty() && !prefix.endsWith(QLatin1Char('/'))) prefix += QLatin1Char('/');
    return prefix + candidate;
}

bool validObjectName(const QString& name) {
    const auto bytes = name.toUtf8();
    if (bytes.isEmpty() || bytes.size() > maximumNameBytes) return false;
    if (hasDotSegment(name) || name.startsWith(QLatin1String(".well-known/acme-challenge/"))) return false;
    for (const QChar c : name) {
        if (c == QLatin1Char('\r') || c == QLatin1Char('\n') || c == QChar(0)) return false;
    }
    return true;
}

QString rfc3986Encode(const QString& text) {
    const QByteArray utf8 = text.toUtf8();
    QByteArray out;
    out.reserve(utf8.size() * 3);
    static constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : utf8) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '.' || c == '_' || c == '~') {
            out.append(char(c));
        } else {
            out.append('%');
            out.append(hex[(c >> 4) & 0x0F]);
            out.append(hex[c & 0x0F]);
        }
    }
    return QString::fromLatin1(out);
}

QString encodeObjectPath(const QString& name) {
    const auto segments = name.split(QLatin1Char('/'));
    QStringList encoded;
    encoded.reserve(segments.size());
    for (const auto& segment : segments) encoded.append(rfc3986Encode(segment));
    return encoded.join(QLatin1Char('/'));
}

QString publicUrl(const QJsonObject& settings, const QString& name) {
    QString base;
    if (settings["linkMode"].toString() == QLatin1String("public") && settings["publicUrlBase"].isString() &&
        !settings["publicUrlBase"].toString().isEmpty()) {
        base = settings["publicUrlBase"].toString();
    } else {
        base = canonicalApiUrl(settings) + QLatin1Char('/') + rfc3986Encode(settings["bucket"].toString());
    }
    while (base.endsWith(QLatin1Char('/'))) base.chop(1);
    return base + QLatin1Char('/') + encodeObjectPath(name);
}

std::optional<ServiceAccount> parseServiceAccountJson(const QString& jsonText, bool allowLoopbackTokenUri, Error* error) {
    const auto fail = [error](const QString& message) -> std::optional<ServiceAccount> {
        if (error) *error = {QStringLiteral("credential_invalid"), message, {}};
        return std::nullopt;
    };
    const QByteArray bytes = jsonText.toUtf8();
    if (bytes.trimmed().isEmpty()) return fail(QStringLiteral("Provide a Google Cloud Service Account JSON key."));
    if (bytes.size() > maximumServiceAccountJsonBytes)
        return fail(QStringLiteral("The Service Account JSON key is too large (maximum 32 KB)."));
    QJsonParseError parse;
    const auto doc = QJsonDocument::fromJson(bytes, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("The Service Account key must be valid JSON."));
    const auto obj = doc.object();
    if (obj["type"].toString() != QLatin1String("service_account"))
        return fail(QStringLiteral("The JSON key must have \"type\": \"service_account\"."));
    const auto email = obj["client_email"].toString().trimmed();
    if (email.isEmpty() || email.size() > 320 || !email.contains(QLatin1Char('@')))
        return fail(QStringLiteral("The Service Account JSON key is missing a valid client_email."));
    for (const QChar c : email) {
        if (c.isSpace() || c.unicode() < 0x21 || c.unicode() == 0x7f)
            return fail(QStringLiteral("The Service Account JSON key has an invalid client_email."));
    }
    const auto key = obj["private_key"].toString();
    const QString dash = QStringLiteral("-----");
    const auto hasPemEnvelope = [&](const QLatin1String label) {
        return key.contains(dash + QLatin1String("BEGIN ") + label + dash) &&
               key.contains(dash + QLatin1String("END ") + label + dash);
    };
    const bool pkcs8 = hasPemEnvelope(QLatin1String("PRIVATE KEY"));
    const bool pkcs1 = hasPemEnvelope(QLatin1String("RSA PRIVATE KEY"));
    if (!pkcs8 && !pkcs1)
        return fail(QStringLiteral("The Service Account JSON key is missing a valid PEM private_key."));
    const auto tokenUri = obj.contains(QLatin1String("token_uri")) && !obj["token_uri"].toString().isEmpty()
                              ? obj["token_uri"].toString()
                              : QStringLiteral("https://oauth2.googleapis.com/token");
    if (!allowedTokenUri(tokenUri, allowLoopbackTokenUri))
        return fail(QStringLiteral("The Service Account JSON key has an unsupported token_uri."));
    return ServiceAccount{email, key, tokenUri};
}

Error namedCredentials(const QJsonObject& profile, const QMap<QString, QString>& values, QStringList* names) {
    if (profile["provider"].toString() != providerId)
        return {QStringLiteral("credential_invalid"), QStringLiteral("Not a Google Cloud Storage destination."), {}};
    if (names) *names = {serviceAccountKey()};
    if (values.isEmpty()) return {};
    const bool allowLoopback = isLoopbackUrl(profile["settings"].toObject()["apiUrl"].toString());
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (it.key() != serviceAccountKey())
            return {QStringLiteral("credential_invalid"), QStringLiteral("Unknown credential field for Google Cloud Storage."), {}};
        Error e;
        if (!parseServiceAccountJson(it.value(), allowLoopback, &e)) return e;
    }
    return {};
}
}
