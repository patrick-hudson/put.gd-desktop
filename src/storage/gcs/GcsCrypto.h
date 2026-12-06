#pragma once
#include "GcsCommon.h"
#include <QByteArray>
#include <QDateTime>
#include <QString>

namespace putgd::gcs {
// OpenSSL EVP cryptographic primitives for putgd-gcs-worker and unit tests (#2339).
// Never linked by the resident or UI binaries.

struct V4SignRequest {
    QString apiUrl;          // e.g. "https://storage.googleapis.com" or loopback "http://127.0.0.1:<port>"
    QString bucket;
    QString objectName;
    QString clientEmail;
    QString privateKeyPem;
    QDateTime timestampUtc;
    qint64 expiresSeconds = maximumSignedUrlSeconds;
    QString method = QStringLiteral("GET");
};

struct V4SignedParts {
    QString canonicalRequest;
    QString stringToSign;
    QString signatureHex;
    QString signedUrl;
    QDateTime expiresAtUtc;
};

// Base64url encoding without '=' padding (RFC 7515).
QByteArray base64Url(const QByteArray& raw);

// Signs `data` with RSASSA-PKCS1-v1_5 + SHA-256 using a PEM-encoded RSA private key.
// Never includes key material in error messages.
QByteArray signRs256(const QString& privateKeyPem, const QByteArray& data, Error* error = nullptr);

// Builds a Google OAuth2 Service Account JWT assertion signed with RS256.
QByteArray createOAuthJwt(const ServiceAccount& account, const QString& scope, qint64 issuedAtEpochSeconds,
                          qint64 lifetimeSeconds = 3600, Error* error = nullptr);

// Builds a Google Cloud Storage V4 Signed URL (GOOG4-RSA-SHA256) and returns intermediate
// canonical forms for deterministic verification.
std::optional<V4SignedParts> signV4Url(const V4SignRequest& request, Error* error = nullptr);
}
