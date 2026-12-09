#include "R2Settings.h"
#include <QJsonArray>
#include <QRegularExpression>
#include "PublicUrl.h"
#include <QUrl>
#include "putgd/strings/storage.h"
namespace putgd::r2 {
namespace {
// Whole-string matches (\A...\z): "^...$" would also accept a trailing newline, and a saved
// account or bucket ending in one would build another host or key.
QRegularExpression whole(const char* pattern) {return QRegularExpression(QRegularExpression::anchoredPattern(QString::fromLatin1(pattern)));}
const QRegularExpression& accountPattern() {static const QRegularExpression value = whole("[0-9a-f]{32}");return value;}
const QRegularExpression& bucketPattern() {static const QRegularExpression value = whole("[a-z0-9][a-z0-9-]{1,61}[a-z0-9]");return value;}
// The account endpoint host: ACCOUNT, an optional jurisdiction, then r2.cloudflarestorage.com.
const QRegularExpression& hostPattern() {static const QRegularExpression value = whole("([0-9a-f]{32})(?:\\.(eu|fedramp))?\\.r2\\.cloudflarestorage\\.com");return value;}
Error fieldError(const QString& field, const QString& message) {return {"s3_settings_invalid", message, {{"field", field}}};}
std::optional<std::pair<QString, QString>> accountHost(const QUrl& url) {
    if (!url.isValid() || url.scheme() != QLatin1String("https") || !url.userInfo().isEmpty() || url.port() != -1 || url.hasQuery() || url.hasFragment()) return {};
    const auto match = hostPattern().match(url.host().toLower());
    if (!match.hasMatch()) return {};
    return std::pair{match.captured(1), match.captured(2).isEmpty() ? QStringLiteral("default") : match.captured(2)};
}
}
const QStringList& settingKeys() {
    static const QStringList keys{"accountId", "jurisdiction", "bucket", "objectPrefix", "linkMode", "linkValidityDays", "publicUrlBase",
                                  "connectTimeoutMs", "requestTimeoutMs", "lowSpeedBytesPerSecond", "lowSpeedTimeSeconds"};
    return keys;
}
QJsonObject defaults() {
    return {{"accountId", ""}, {"jurisdiction", "default"}, {"bucket", ""}, {"objectPrefix", ""}, {"linkMode", "presigned"}, {"linkValidityDays", 7},
            {"publicUrlBase", QJsonValue::Null}, {"connectTimeoutMs", 5000}, {"requestTimeoutMs", 60000}, {"lowSpeedBytesPerSecond", 1}, {"lowSpeedTimeSeconds", 30}};
}
bool accountIdValid(const QString& accountId) {return accountPattern().match(accountId).hasMatch();}
bool jurisdictionValid(const QString& jurisdiction) {return jurisdiction == QLatin1String("default") || jurisdiction == QLatin1String("eu") || jurisdiction == QLatin1String("fedramp");}
bool bucketValid(const QString& bucket) {return bucketPattern().match(bucket).hasMatch();}
QString endpoint(const QString& accountId, const QString& jurisdiction) {
    return "https://" + accountId + (jurisdiction == QLatin1String("default") ? QString() : "." + jurisdiction) + ".r2.cloudflarestorage.com";
}
QJsonObject s3Settings(const QJsonObject& settings) {
    QJsonObject s3{{"bucket", settings["bucket"]}, {"region", "auto"}, {"endpoint", endpoint(settings["accountId"].toString(), settings["jurisdiction"].toString())},
                   {"objectPrefix", settings["objectPrefix"]}, {"storageClass", "STANDARD"}, {"aclMode", "omit"}, {"publicUrlBase", settings["publicUrlBase"]},
                   {"addressing", "path"}, {"linkMode", settings["linkMode"]}, {"linkValidityDays", settings["linkValidityDays"]}};
    for (const auto& key : {"connectTimeoutMs", "requestTimeoutMs", "lowSpeedBytesPerSecond", "lowSpeedTimeSeconds"}) s3[key] = settings[key];
    return s3;
}
std::optional<S3ApiAddress> parseS3ApiAddress(const QString& text) {
    // The raw text, never a decoded URL: Qt would turn %2D into "-" and the like, so anything
    // percent-encoded is refused rather than read as something it does not say.
    static const QRegularExpression address(QRegularExpression::anchoredPattern(QStringLiteral(
        "https://([0-9A-Fa-f]{32})(?:\\.(eu|fedramp))?\\.r2\\.cloudflarestorage\\.com(?:/([^/?#]*))?/?")), QRegularExpression::CaseInsensitiveOption);
    const auto trimmed = text.trimmed();
    if (trimmed.contains('%')) return {};
    const auto match = address.match(trimmed);
    if (!match.hasMatch()) return {};
    const auto bucket = match.captured(3);
    if (!bucket.isEmpty() && !bucketValid(bucket)) return {};
    return S3ApiAddress{match.captured(1).toLower(), match.captured(2).isEmpty() ? QStringLiteral("default") : match.captured(2).toLower(), bucket};
}
std::optional<QJsonObject> fromS3Settings(const QJsonObject& s3) {
    const QUrl url(s3["endpoint"].toString(), QUrl::StrictMode);
    const auto host = accountHost(url);
    const auto path = url.path();
    if (!host || !(path.isEmpty() || path == QLatin1String("/")) || !bucketValid(s3["bucket"].toString()) || s3["storageClass"].toString() != QLatin1String("STANDARD")) return {};
    QJsonObject r2{{"accountId", host->first}, {"jurisdiction", host->second}, {"bucket", s3["bucket"]}, {"objectPrefix", s3["objectPrefix"]},
                   {"linkMode", s3["linkMode"].toString("public")}, {"linkValidityDays", s3["linkValidityDays"].toInt(7)},
                   {"publicUrlBase", s3["publicUrlBase"].isString() ? s3["publicUrlBase"] : QJsonValue(QJsonValue::Null)}};
    for (const auto& key : {"connectTimeoutMs", "requestTimeoutMs", "lowSpeedBytesPerSecond", "lowSpeedTimeSeconds"}) r2[key] = s3[key];
    // Expiring links never use Link domain: one R2 couldn't use, such as the S3 API address, isn't
    // carried over into a field the R2 form would then refuse (#1699).
    if (r2["linkMode"] == QLatin1String("presigned") && !problem(r2, QStringLiteral("publicUrlBase")).isEmpty()) r2["publicUrlBase"] = QJsonValue::Null;
    return r2;
}
QString problem(const QJsonObject& settings, const QString& field) {
    const auto value = settings[field];
    if (field == QLatin1String("accountId")) {
        if (value.toString().isEmpty()) return putgd::strings::storage::r2_settings::enter_the_account_id_to();
        if (!value.isString() || !accountIdValid(value.toString()))
            return putgd::strings::storage::r2_settings::account_id_must_be_32();
    } else if (field == QLatin1String("jurisdiction")) {
        if (!value.isString() || !jurisdictionValid(value.toString())) return putgd::strings::storage::r2_settings::change_jurisdiction_to_eu_fedramp();
    } else if (field == QLatin1String("bucket")) {
        if (value.toString().isEmpty()) return putgd::strings::storage::r2_settings::enter_a_bucket_name_to();
        if (!value.isString() || !bucketValid(value.toString()))
            return putgd::strings::storage::r2_settings::r2_bucket_names_have_3();
    } else if (field == QLatin1String("publicUrlBase") && !value.isNull()) {
        // The bucket's public address: its r2.dev address or a custom domain, HTTPS, with no
        // credentials, query or fragment. The S3 API address never serves public reads.
        const auto text = value.toString();
        const QUrl url(text, QUrl::StrictMode);
        if (!value.isString() || text.isEmpty() || text.contains('\n') || !url.isValid() || url.scheme() != QLatin1String("https") || url.host().isEmpty() ||
            !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment())
            return putgd::strings::storage::r2_settings::enter_the_buckets_address_such();
        if (s3CloudflareR2Endpoint(text))
            return putgd::strings::storage::r2_settings::that_is_the_buckets_s3();
    }
    return {};
}
Error validate(const QJsonObject& settings) {
    for (auto it = settings.begin(); it != settings.end(); ++it)
        if (!settingKeys().contains(it.key())) return {"s3_settings_invalid", putgd::strings::storage::r2_settings::settings_unknown_field(it.key()), {}};
    for (const auto& key : settingKeys())
        if (!settings.contains(key)) return {"s3_settings_invalid", putgd::strings::storage::r2_settings::settings_missing_field(key), {}};
    for (const auto& field : {QStringLiteral("accountId"), QStringLiteral("jurisdiction"), QStringLiteral("bucket"), QStringLiteral("publicUrlBase")})
        if (const auto message = problem(settings, field); !message.isEmpty()) return fieldError(field, message);
    const auto link = settings["linkMode"].toString();
    const auto days = settings["linkValidityDays"];
    if ((link != QLatin1String("public") && link != QLatin1String("presigned")) || !days.isDouble() || days.toDouble() != days.toInt() || days.toInt() < 1 || days.toInt() > 7)
        return {"s3_settings_invalid", putgd::strings::storage::r2_settings::invalid_cloudflare_r2_settings_links(), {}};
    // The S3 rules the resident applies to the derived settings (#1699): checked here too, so Move
    // never switches the form to settings the resident then refuses.
    const auto prefix = settings["objectPrefix"];
    if (!prefix.isString() || prefix.toString().toUtf8().size() > 1022 || prefix.toString().contains(QChar(0)))
        return fieldError(QStringLiteral("objectPrefix"), putgd::strings::storage::r2_settings::folder_in_bucket_is_at());
    for (const auto& key : {QStringLiteral("connectTimeoutMs"), QStringLiteral("requestTimeoutMs"), QStringLiteral("lowSpeedBytesPerSecond"), QStringLiteral("lowSpeedTimeSeconds")}) {
        const auto value = settings[key];
        if (!value.isDouble() || value.toDouble() < 1 || value.toDouble() > 2147483647 || value.toDouble() != qint64(value.toDouble()))
            return fieldError(key, putgd::strings::storage::r2_settings::advanced_connection_settings_must_be());
    }
    return {};
}
}
