#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QtGlobal>
#include <optional>

namespace putgd::gdrive {
// Google Drive API v3 destination rules (#2346).
// Qt Core only: no network or OpenSSL types, so the resident and UI link neither.
inline const QString providerId = QStringLiteral("google-drive");
inline const QString driveFileScope = QStringLiteral("https://www.googleapis.com/auth/drive.file");
inline const QString defaultApiUrl = QStringLiteral("https://www.googleapis.com");
inline const QString defaultAuthUri = QStringLiteral("https://accounts.google.com/o/oauth2/v2/auth");
inline const QString defaultTokenUri = QStringLiteral("https://oauth2.googleapis.com/token");
inline const QString defaultRevokeUri = QStringLiteral("https://oauth2.googleapis.com/revoke");
inline const QString rootFolderId = QStringLiteral("root");
inline const QString folderMimeType = QStringLiteral("application/vnd.google-apps.folder");
inline const QString publicationPropertyKey = QStringLiteral("putgd_publication_id");
inline const QString sha256PropertyKey = QStringLiteral("putgd_sha256");

inline constexpr qint64 maximumObjectBytes = 5LL * 1024 * 1024 * 1024 * 1024; // Drive: 5 TiB
inline constexpr int maximumNameBytes = 255;                                   // UTF-8 bytes per file/folder name
inline constexpr qint64 chunkGranularityBytes = 256LL * 1024;                  // Drive resumable chunk multiple
inline constexpr qint64 maximumClientJsonBytes = 32 * 1024;                    // Desktop OAuth client JSON limit

inline QString oauthClientKey() { return QStringLiteral("oauthClientJson"); }
inline QString oauthSessionKey() { return QStringLiteral("oauthSessionJson"); }

struct UploadPolicy {
    qint64 resumableThresholdBytes = 5LL * 1024 * 1024; // Google Drive API v3 documented 5 MiB multipart limit
    qint64 chunkBytes = 8LL * 1024 * 1024;
};

struct OAuthClient {
    QString clientId;
    QString clientSecret;
    QString authUri;
    QString tokenUri;
    QString revokeUri;
};

struct OAuthSession {
    QString refreshToken;
    QString accessToken;
    qint64 expiresAt = 0; // UTC epoch seconds
    QString clientId;
    QString tokenUri;
    QString revokeUri;
    QString accountId;
    QString accountEmail;
    QString accountName;
    QString apiOrigin;
};

// True only when both PUTGD_GDRIVE_OAUTH_CLIENT_ID and PUTGD_GDRIVE_OAUTH_CLIENT_SECRET
// were configured at build time. Never exposes the secret to the resident or UI.
bool hasBuiltInOAuthClient();

QJsonObject defaults();
bool isLoopbackUrl(const QString& urlText);
QString canonicalApiUrl(const QJsonObject& settings);
bool validFolderId(const QString& id);
bool validAccountId(const QString& id);
bool validFileName(const QString& name);
Error validateSettings(const QJsonObject& settings);
QJsonObject diagnosticSettings(const QJsonObject& settings);

// Escapes backslashes and single quotes for Google Drive v3 files.list `q` string literals.
QString escapeQueryString(const QString& text);

// RFC 7636 S256 PKCE code challenge: BASE64URL-ENCODE(SHA256(ASCII(code_verifier))).
QString computePkceChallengeS256(const QString& verifier);

// Pure validation of a Google Cloud Console Desktop ("installed") OAuth client JSON document.
std::optional<OAuthClient> parseOAuthClientJson(const QString& jsonText, bool allowLoopbackEndpoints, Error* error = nullptr);

// Validates that an OAuth authorization URL emitted by the worker targets Google's HTTPS
// authorization endpoint (or literal loopback HTTP only for loopback test fixtures) and
// redirects strictly to http://127.0.0.1:<port>/callback.
bool authUrlAllowed(const QUrl& url, const QJsonObject& settings);

// Validates that a resumable upload session URI belongs to the configured Drive upload origin.
bool validUploadUri(const QString& uri, const QJsonObject& settings);

// Parse and serialize the OAuth2 session stored in CredentialStore under oauthSessionKey().
std::optional<OAuthSession> parseOAuthSessionJson(const QString& jsonText);
QString serializeOAuthSession(const OAuthSession& session);

// SetupService named-credential contract for Google Drive ("oauthClientJson" — optional user override).
Error namedCredentials(const QJsonObject& profile, const QMap<QString, QString>& values, QStringList* names = nullptr);

// Strips query/fragment tokens (such as resumable upload_id) from Drive URLs in test journals.
QJsonValue redactSensitiveTestFields(const QJsonValue& value);
}
