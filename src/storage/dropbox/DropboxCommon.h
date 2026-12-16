#pragma once
#include "core/Error.h"
#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QtGlobal>
#include <optional>

namespace putgd::dropbox {
// Dropbox API v2 destination rules (#2359).
// Qt Core only: no network or OpenSSL types, so the resident and UI link neither.
inline const QString providerId = QStringLiteral("dropbox");
inline const QString oauthScope = QStringLiteral(
    "account_info.read files.metadata.read files.content.write sharing.read sharing.write");
inline const QString defaultApiUrl = QStringLiteral("https://api.dropboxapi.com");
inline const QString defaultContentUrl = QStringLiteral("https://content.dropboxapi.com");
inline const QString defaultAuthUri = QStringLiteral("https://www.dropbox.com/oauth2/authorize");
inline const QString defaultTokenUri = QStringLiteral("https://api.dropboxapi.com/oauth2/token");
inline const QString defaultRevokeUri = QStringLiteral("https://api.dropboxapi.com/2/auth/token/revoke");

inline constexpr quint16 redirectPortMin = 45821;
inline constexpr quint16 redirectPortMax = 45824;
inline constexpr qint64 maximumObjectBytes = 350LL * 1024 * 1024 * 1024; // Dropbox upload_session limit: 350 GiB
inline constexpr int maximumNameBytes = 255;                              // UTF-8 bytes per file/folder name
inline constexpr int maximumFolderPathBytes = 1024;
inline constexpr qint64 contentHashBlockBytes = 4LL * 1024 * 1024;        // Dropbox content_hash block size (4 MiB)
inline constexpr qint64 singleShotThresholdBytes = 150LL * 1024 * 1024;   // Dropbox files/upload limit (150 MiB)
inline constexpr qint64 chunkGranularityBytes = 4LL * 1024 * 1024;        // Recommended 4 MiB upload_session chunk multiple

inline QString appKeyKey() { return QStringLiteral("appKey"); }
inline QString oauthSessionKey() { return QStringLiteral("oauthSessionJson"); }
inline const QStringList& requiredScopes() {
    static const QStringList scopes{
        QStringLiteral("account_info.read"),
        QStringLiteral("files.metadata.read"),
        QStringLiteral("files.content.write"),
        QStringLiteral("sharing.read"),
        QStringLiteral("sharing.write")};
    return scopes;
}

struct UploadPolicy {
    qint64 resumableThresholdBytes = singleShotThresholdBytes;
    qint64 chunkBytes = 8LL * 1024 * 1024;
};

struct OAuthSession {
    QString refreshToken;
    QString accessToken;
    qint64 expiresAt = 0; // UTC epoch seconds
    QString appKey;
    QString tokenUri;
    QString revokeUri;
    QString accountId;
    QString accountEmail;
    QString accountName;
    QString apiOrigin;
};

// True only when PUTGD_DROPBOX_APP_KEY was configured at build time.
// Never exposes the App key value to the resident or UI.
bool hasBuiltInOAuthClient();
QString builtInAppNamespace();

QJsonObject defaults();
bool isLoopbackUrl(const QString& urlText);
QString canonicalApiUrl(const QJsonObject& settings);
QString contentApiBase(const QJsonObject& settings);
QString authUriFor(const QJsonObject& settings);
QString tokenUriFor(const QJsonObject& settings);
QString revokeUriFor(const QJsonObject& settings);

bool validAppKey(const QString& appKey);
bool validAccountId(const QString& id);
bool validFileName(const QString& name);
bool validFolderPath(const QString& path);
QString joinDropboxPath(const QString& folderPath, const QString& fileName);

Error validateSettings(const QJsonObject& settings);
QJsonObject diagnosticSettings(const QJsonObject& settings);

// Encodes a JSON object strictly as US-ASCII (escaping all non-ASCII UTF-16 code units as \uXXXX)
// as required by Dropbox's Dropbox-API-Arg HTTP request header.
QByteArray encodeDropboxApiArg(const QJsonObject& obj);

// RFC 7636 S256 PKCE code challenge: BASE64URL-ENCODE(SHA256(ASCII(code_verifier))).
QString computePkceChallengeS256(const QString& verifier);

// Dropbox block-wise SHA-256 content_hash (4 MiB blocks, SHA-256 of concatenated raw block digests).
QByteArray computeContentHash(QByteArrayView data);

// Non-secret 128-bit salted SHA-256 fingerprint identifying a Dropbox App Folder namespace without
// exposing the raw App key in receipts or upload checkpoints.
QString appNamespaceHash(const QString& appKey);

// Verifies that all required least-privilege scopes are present in a space-delimited scope string.
bool scopeSatisfiesRequired(const QString& scopeText);

// Validates that an OAuth authorization URL emitted by the worker targets Dropbox's HTTPS
// authorization endpoint (or literal loopback HTTP only for loopback test fixtures), requests
// offline PKCE S256 with the exact least-privilege scope set, and redirects strictly to
// http://127.0.0.1:<45821..45824>/callback.
bool authUrlAllowed(const QUrl& url, const QJsonObject& settings);

// Parse and serialize the OAuth2 session stored in CredentialStore under oauthSessionKey().
// When allowPartial is true (for sign-out / revocation of a partial sign-in session), accountId
// and/or refreshToken may be absent as long as refreshToken or accessToken is present.
std::optional<OAuthSession> parseOAuthSessionJson(const QString& jsonText, bool allowPartial = false);
QString serializeOAuthSession(const OAuthSession& session);

// SetupService named-credential contract for Dropbox ("appKey" — optional user override).
Error namedCredentials(const QJsonObject& profile, const QMap<QString, QString>& values, QStringList* names = nullptr);

// Strips tokens and share-link query secrets (such as rlkey) from Dropbox test journals.
QJsonValue redactSensitiveTestFields(const QJsonValue& value);
}
