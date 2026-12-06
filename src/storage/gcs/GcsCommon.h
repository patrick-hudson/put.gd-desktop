#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <optional>

namespace putgd::gcs {
// Google Cloud Storage JSON API v1 destination rules (#2339).
// Qt Core only: no network or OpenSSL types, so the resident and UI link neither.
inline const QString providerId = QStringLiteral("gcs");
inline constexpr qint64 maximumObjectBytes = 5LL * 1024 * 1024 * 1024 * 1024; // GCS: 5 TiB
inline constexpr int maximumNameBytes = 1024;                                  // UTF-8 bytes per object name
inline constexpr int maximumLinkDays = 7;                                      // V4 Signed URL max: 7 days (604800s)
inline constexpr qint64 maximumSignedUrlSeconds = 7LL * 86400;
inline constexpr qint64 chunkGranularityBytes = 256LL * 1024;                  // GCS resumable chunk multiple
inline constexpr qint64 maximumServiceAccountJsonBytes = 32 * 1024;

inline QString serviceAccountKey() { return QStringLiteral("serviceAccountJson"); }

struct UploadPolicy {
    qint64 resumableThresholdBytes = 8LL * 1024 * 1024;
    qint64 chunkBytes = 8LL * 1024 * 1024;
};

struct ServiceAccount {
    QString clientEmail;
    QString privateKeyPem;
    QString tokenUri;
};

QJsonObject defaults();
QStringList storageClasses();
QStringList sharedSettingKeys();
bool isLoopbackUrl(const QString& urlText);
QString canonicalApiUrl(const QJsonObject& settings);
bool validBucketName(const QString& name);
Error validateSettings(const QJsonObject& settings);
QJsonObject diagnosticSettings(const QJsonObject& settings);

// prefix + candidate, with one '/' separator when prefix is non-empty.
QString objectName(const QJsonObject& settings, const QString& candidate);
bool validObjectName(const QString& name);

// Percent-encodes everything except RFC 3986 unreserved characters (including '/').
// Used for the /storage/v1/b/<bucket>/o/<object> path segment and V4 query values.
QString rfc3986Encode(const QString& text);
// Percent-encodes each path segment with RFC 3986 unreserved rules, keeping '/' intact.
QString encodeObjectPath(const QString& name);

// Public URL for an object: publicUrlBase + / + encoded path (when linkMode is "public" and
// publicUrlBase is set), otherwise apiUrl + /<bucket>/<encoded path>.
QString publicUrl(const QJsonObject& settings, const QString& objectName);

// Pure validation of a Google Cloud Service Account JSON document (never echoes secrets).
std::optional<ServiceAccount> parseServiceAccountJson(const QString& jsonText, bool allowLoopbackTokenUri, Error* error = nullptr);

// SetupService named-credential contract for GCS ("serviceAccountJson").
Error namedCredentials(const QJsonObject& profile, const QMap<QString, QString>& values, QStringList* names = nullptr);
}
