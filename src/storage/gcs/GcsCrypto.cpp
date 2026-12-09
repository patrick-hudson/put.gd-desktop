#include "GcsCrypto.h"
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPair>
#include <QUrl>
#include <algorithm>
#include <memory>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include "putgd/strings/storage.h"

namespace putgd::gcs {
namespace {
struct BioDeleter { void operator()(BIO* p) const { BIO_free(p); } };
struct PkeyDeleter { void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); } };
struct MdCtxDeleter { void operator()(EVP_MD_CTX* p) const { EVP_MD_CTX_free(p); } };

QString hostHeader(const QUrl& url) {
    QString host = url.host().toLower();
    if (host.contains(QLatin1Char(':'))) host = QLatin1Char('[') + host + QLatin1Char(']');
    const int port = url.port();
    const int defaultPort = url.scheme() == QLatin1String("https") ? 443 : 80;
    if (port > 0 && port != defaultPort) host += QLatin1Char(':') + QString::number(port);
    return host;
}
}

QByteArray base64Url(const QByteArray& raw) {
    return raw.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}

QByteArray signRs256(const QString& privateKeyPem, const QByteArray& data, Error* error) {
    const auto fail = [error](const QString& code, const QString& message) -> QByteArray {
        if (error) *error = {code, message, {}};
        return {};
    };
    QByteArray pemBytes = privateKeyPem.toUtf8();
    struct Wipe { QByteArray& b; ~Wipe() { if (!b.isEmpty()) OPENSSL_cleanse(b.data(), size_t(b.size())); } } wipe{pemBytes};
    if (pemBytes.isEmpty()) return fail(QStringLiteral("gcs_key_invalid"), putgd::strings::storage::gcs_crypto::the_service_account_key_is());

    std::unique_ptr<BIO, BioDeleter> bio(BIO_new_mem_buf(pemBytes.constData(), int(pemBytes.size())));
    if (!bio) return fail(QStringLiteral("gcs_crypto_error"), putgd::strings::storage::gcs_crypto::couldnt_initialize_the_service_account());

    // Pass a non-interactive empty password callback so an encrypted PEM key fails immediately instead of prompting on stdin.
    auto noPassword = [](char*, int, int, void*) -> int { return 0; };
    std::unique_ptr<EVP_PKEY, PkeyDeleter> pkey(PEM_read_bio_PrivateKey(bio.get(), nullptr, noPassword, nullptr));
    if (!pkey) return fail(QStringLiteral("gcs_key_invalid"), putgd::strings::storage::gcs_crypto::couldnt_parse_the_service_account());
    if (EVP_PKEY_base_id(pkey.get()) != EVP_PKEY_RSA)
        return fail(QStringLiteral("gcs_key_invalid"), putgd::strings::storage::gcs_crypto::the_service_account_key_must());
    if (EVP_PKEY_bits(pkey.get()) < 1024)
        return fail(QStringLiteral("gcs_key_invalid"), putgd::strings::storage::gcs_crypto::the_service_account_rsa_key());

    std::unique_ptr<EVP_MD_CTX, MdCtxDeleter> ctx(EVP_MD_CTX_new());
    if (!ctx) return fail(QStringLiteral("gcs_crypto_error"), putgd::strings::storage::gcs_crypto::couldnt_initialize_sha_256_signing());
    if (EVP_DigestSignInit(ctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1)
        return fail(QStringLiteral("gcs_crypto_error"), putgd::strings::storage::gcs_crypto::couldnt_start_rs256_signing());

    size_t sigLen = 0;
    if (EVP_DigestSign(ctx.get(), nullptr, &sigLen, reinterpret_cast<const unsigned char*>(data.constData()), size_t(data.size())) != 1 || sigLen == 0)
        return fail(QStringLiteral("gcs_crypto_error"), putgd::strings::storage::gcs_crypto::signature_size_failed());

    QByteArray signature(qsizetype(sigLen), Qt::Uninitialized);
    if (EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(signature.data()), &sigLen,
                       reinterpret_cast<const unsigned char*>(data.constData()), size_t(data.size())) != 1)
        return fail(QStringLiteral("gcs_crypto_error"), putgd::strings::storage::gcs_crypto::sign_failed());
    signature.resize(qsizetype(sigLen));
    return signature;
}

QByteArray createOAuthJwt(const ServiceAccount& account, const QString& scope, qint64 issuedAtEpochSeconds,
                          qint64 lifetimeSeconds, Error* error) {
    if (lifetimeSeconds <= 0 || lifetimeSeconds > 3600) {
        if (error) *error = {QStringLiteral("gcs_crypto_error"), putgd::strings::storage::gcs_crypto::oauth_jwt_lifetime_must_be(), {}};
        return {};
    }
    const QByteArray header = QJsonDocument(QJsonObject{{"alg", QStringLiteral("RS256")}, {"typ", QStringLiteral("JWT")}}).toJson(QJsonDocument::Compact);
    const QByteArray claims = QJsonDocument(QJsonObject{
        {"aud", account.tokenUri},
        {"exp", double(issuedAtEpochSeconds + lifetimeSeconds)},
        {"iat", double(issuedAtEpochSeconds)},
        {"iss", account.clientEmail},
        {"scope", scope},
    }).toJson(QJsonDocument::Compact);
    const QByteArray signingInput = base64Url(header) + '.' + base64Url(claims);
    const QByteArray sig = signRs256(account.privateKeyPem, signingInput, error);
    if (sig.isEmpty()) return {};
    return signingInput + '.' + base64Url(sig);
}

std::optional<V4SignedParts> signV4Url(const V4SignRequest& request, Error* error) {
    const auto fail = [error](const QString& code, const QString& message) -> std::optional<V4SignedParts> {
        if (error) *error = {code, message, {}};
        return std::nullopt;
    };
    if (request.expiresSeconds < 1 || request.expiresSeconds > maximumSignedUrlSeconds)
        return fail(QStringLiteral("gcs_settings_invalid"), putgd::strings::storage::gcs_crypto::gcs_v4_urls_must_expire());
    if (!request.timestampUtc.isValid())
        return fail(QStringLiteral("gcs_crypto_error"), putgd::strings::storage::gcs_crypto::invalid_signing_timestamp());
    const QUrl base(request.apiUrl.isEmpty() ? QStringLiteral("https://storage.googleapis.com") : request.apiUrl, QUrl::StrictMode);
    if (!base.isValid() || base.host().isEmpty() || (base.scheme() != QLatin1String("https") && !isLoopbackUrl(base.toString())))
        return fail(QStringLiteral("gcs_settings_invalid"), putgd::strings::storage::gcs_crypto::invalid_google_cloud_storage_api());

    const QDateTime utc = request.timestampUtc.toUTC();
    const QString requestTimestamp = utc.toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'"));
    const QString datestamp = utc.toString(QStringLiteral("yyyyMMdd"));
    const QString credentialScope = datestamp + QStringLiteral("/auto/storage/goog4_request");
    const QString credential = request.clientEmail + QLatin1Char('/') + credentialScope;

    QString basePath = base.path(QUrl::FullyEncoded);
    while (basePath.endsWith(QLatin1Char('/'))) basePath.chop(1);
    const QString canonicalUri = basePath + QLatin1Char('/') + rfc3986Encode(request.bucket) + QLatin1Char('/') + encodeObjectPath(request.objectName);

    QList<QPair<QString, QString>> params{
        {QStringLiteral("X-Goog-Algorithm"), QStringLiteral("GOOG4-RSA-SHA256")},
        {QStringLiteral("X-Goog-Credential"), credential},
        {QStringLiteral("X-Goog-Date"), requestTimestamp},
        {QStringLiteral("X-Goog-Expires"), QString::number(request.expiresSeconds)},
        {QStringLiteral("X-Goog-SignedHeaders"), QStringLiteral("host")},
    };
    std::sort(params.begin(), params.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    QStringList encodedParams;
    encodedParams.reserve(params.size());
    for (const auto& [k, v] : params)
        encodedParams.append(rfc3986Encode(k) + QLatin1Char('=') + rfc3986Encode(v));
    const QString canonicalQuery = encodedParams.join(QLatin1Char('&'));

    const QString host = hostHeader(base);
    const QString canonicalHeaders = QStringLiteral("host:") + host + QLatin1Char('\n');
    const QString signedHeaders = QStringLiteral("host");
    const QString canonicalRequest = request.method.toUpper() + QLatin1Char('\n') +
                                     canonicalUri + QLatin1Char('\n') +
                                     canonicalQuery + QLatin1Char('\n') +
                                     canonicalHeaders + QLatin1Char('\n') +
                                     signedHeaders + QLatin1Char('\n') +
                                     QStringLiteral("UNSIGNED-PAYLOAD");

    const QByteArray canonicalHashHex = QCryptographicHash::hash(canonicalRequest.toUtf8(), QCryptographicHash::Sha256).toHex();
    const QString stringToSign = QStringLiteral("GOOG4-RSA-SHA256\n") +
                                 requestTimestamp + QLatin1Char('\n') +
                                 credentialScope + QLatin1Char('\n') +
                                 QString::fromLatin1(canonicalHashHex);

    const QByteArray sig = signRs256(request.privateKeyPem, stringToSign.toUtf8(), error);
    if (sig.isEmpty()) return std::nullopt;
    const QString sigHex = QString::fromLatin1(sig.toHex());

    const QString signedUrl = base.scheme() + QStringLiteral("://") + host + canonicalUri +
                              QLatin1Char('?') + canonicalQuery + QStringLiteral("&X-Goog-Signature=") + sigHex;
    return V4SignedParts{canonicalRequest, stringToSign, sigHex, signedUrl, utc.addSecs(request.expiresSeconds)};
}
}
