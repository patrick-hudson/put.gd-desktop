// putgd-gdrive-worker: one Google Drive API v3 / OAuth2 request per process (#2346).
//
// The resident writes one request line on stdin: {schemaVersion:1, method, destination,
// credentials:{oauthClientJson?, oauthSessionJson?}, policy:{...}, ...}. Secrets arrive
// only on stdin, never in argv or the environment, and are scrubbed before exit.
#include "GDriveBuiltInOAuth.h"
#include "GDriveCommon.h"
#include "core/BuildInfo.h"
#include "core/CaBundle.h"
#include "core/StorageProvider.h"
#include "storage/worker/WorkerStdio.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <atomic>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include "putgd/strings/storage.h"

#ifndef PUTGD_GDRIVE_OAUTH_CLIENT_ID
#define PUTGD_GDRIVE_OAUTH_CLIENT_ID ""
#endif
#ifndef PUTGD_GDRIVE_OAUTH_CLIENT_SECRET
#define PUTGD_GDRIVE_OAUTH_CLIENT_SECRET ""
#endif

namespace putgd::gdrive {
namespace {
constexpr qint64 maximumLine = 256 * 1024;
constexpr qint64 maximumResponseBytes = 8 * 1024 * 1024;
constexpr int maxLoopbackRequests = 32;
constexpr int maxLoopbackHeaderBytes = 16 * 1024;
constexpr int signInTimeoutMs = 20 * 60 * 1000;
constexpr int maxListPages = 20;
constexpr int maxFoldersReturned = 500;
const QString fileMetaFields = QStringLiteral(
    "id,name,size,md5Checksum,headRevisionId,version,webViewLink,resourceKey,trashed,parents,appProperties");

worker::Stdio stdio{maximumLine, QStringLiteral("gdrive")};
auto& cancelled = stdio.cancelled;
bool cancelShielded = false;
bool isCancelled() { return !cancelShielded && cancelled.load(); }

struct CancelShield {
    bool previous;
    CancelShield() : previous(cancelShielded) { cancelShielded = true; }
    ~CancelShield() { cancelShielded = previous; }
};

void cleanse(QString& s) {
    if (!s.isEmpty()) {
        OPENSSL_cleanse(s.data(), size_t(s.size()) * sizeof(QChar));
        s.clear();
    }
}

void cleanse(QByteArray& b) {
    if (!b.isEmpty()) {
        OPENSSL_cleanse(b.data(), size_t(b.size()));
        b.clear();
    }
}

void cleanseClient(OAuthClient& c) {
    cleanse(c.clientId);
    cleanse(c.clientSecret);
}

void cleanseSession(OAuthSession& s) {
    cleanse(s.refreshToken);
    cleanse(s.accessToken);
}

Error checkpoint(const QJsonObject& journal) { return stdio.checkpoint(journal); }

Error stoppedError() {
    return {QStringLiteral("cancelled"),
            putgd::strings::storage::gdrive_worker_main::cancelled_requests_already_sent_to(), {}};
}

std::optional<QString> randomBase64Url(int byteCount) {
    QByteArray buf(byteCount, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<unsigned char*>(buf.data()), byteCount) != 1) {
        cleanse(buf);
        return std::nullopt;
    }
    QString encoded = QString::fromLatin1(buf.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
    cleanse(buf);
    return encoded;
}

bool constantTimeEquals(const QByteArray& a, const QByteArray& b) {
    return a.size() == b.size() && !a.isEmpty() && CRYPTO_memcmp(a.constData(), b.constData(), size_t(a.size())) == 0;
}

// One-shot sequential QIODevice so Qt Network never silently replays a mutation on disconnect.
class OneShot final : public QIODevice {
public:
    explicit OneShot(QByteArray bytes) : bytes_(std::move(bytes)), length_(bytes_.size()) {}
    OneShot(const QString& path, qint64 offset, qint64 length)
        : file_(path), offset_(offset), length_(length), fromFile_(true) {}
    bool open(OpenMode mode) override {
        if (fromFile_ && (!file_.open(QIODevice::ReadOnly) || !file_.seek(offset_))) return false;
        return QIODevice::open(mode);
    }
    void close() override { if (fromFile_) file_.close(); QIODevice::close(); }
    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return (length_ - read_) + QIODevice::bytesAvailable(); }
    bool atEnd() const override { return read_ >= length_ && QIODevice::bytesAvailable() == 0; }
    bool reset() override { return false; }
    qint64 size() const override { return length_; }
    qint64 consumed() const { return consumed_.load(); }
protected:
    qint64 readData(char* data, qint64 maximum) override {
        const auto want = qMin(maximum, length_ - read_);
        if (want <= 0) return read_ >= length_ ? -1 : 0;
        qint64 n = 0;
        if (fromFile_) n = file_.read(data, want);
        else { std::memcpy(data, bytes_.constData() + read_, size_t(want)); n = want; }
        if (n > 0) { read_ += n; consumed_ = read_; }
        return n;
    }
    qint64 writeData(const char*, qint64) override { return -1; }
private:
    QByteArray bytes_;
    QFile file_;
    qint64 offset_ = 0, length_ = 0, read_ = 0;
    std::atomic<qint64> consumed_{0};
    bool fromFile_ = false;
};

// Sequential multipart/related body streaming prefix + file + suffix without buffering the file in RAM.
class MultipartOneShot final : public QIODevice {
public:
    MultipartOneShot(QByteArray prefix, const QString& path, qint64 fileLength, QByteArray suffix)
        : prefix_(std::move(prefix)), file_(path), fileLength_(fileLength), suffix_(std::move(suffix)),
          total_(prefix_.size() + fileLength_ + suffix_.size()) {}
    bool open(OpenMode mode) override {
        if (fileLength_ > 0 && !file_.open(QIODevice::ReadOnly)) return false;
        return QIODevice::open(mode);
    }
    void close() override { if (file_.isOpen()) file_.close(); QIODevice::close(); }
    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return (total_ - pos_) + QIODevice::bytesAvailable(); }
    bool atEnd() const override { return pos_ >= total_ && QIODevice::bytesAvailable() == 0; }
    bool reset() override { return false; }
    qint64 size() const override { return total_; }
    qint64 consumed() const { return consumed_.load(); }
protected:
    qint64 readData(char* data, qint64 maximum) override {
        if (pos_ >= total_) return -1;
        qint64 written = 0;
        while (written < maximum && pos_ < total_) {
            const qint64 rem = maximum - written;
            if (pos_ < prefix_.size()) {
                const qint64 take = qMin(rem, prefix_.size() - pos_);
                std::memcpy(data + written, prefix_.constData() + pos_, size_t(take));
                pos_ += take;
                written += take;
            } else if (pos_ < prefix_.size() + fileLength_) {
                const qint64 fileRem = prefix_.size() + fileLength_ - pos_;
                const qint64 n = file_.read(data + written, qMin(rem, fileRem));
                if (n <= 0) return written > 0 ? written : -1;
                pos_ += n;
                written += n;
            } else {
                const qint64 sOff = pos_ - prefix_.size() - fileLength_;
                const qint64 take = qMin(rem, suffix_.size() - sOff);
                std::memcpy(data + written, suffix_.constData() + sOff, size_t(take));
                pos_ += take;
                written += take;
            }
        }
        consumed_ = pos_;
        return written;
    }
    qint64 writeData(const char*, qint64) override { return -1; }
private:
    QByteArray prefix_;
    QFile file_;
    qint64 fileLength_ = 0;
    QByteArray suffix_;
    qint64 total_ = 0, pos_ = 0;
    std::atomic<qint64> consumed_{0};
};

struct Response {
    int status = 0;
    QByteArray body;
    QJsonObject json;
    QString location;
    QString range;
    QUrl finalUrl;
    bool transport = false;
    bool aborted = false;
    QString detail;
    bool ok() const { return status >= 200 && status < 300; }
    QString reason() const {
        const auto errors = json["error"].toObject()["errors"].toArray();
        if (!errors.isEmpty()) return errors.first().toObject()["reason"].toString();
        return json["error"].toString();
    }
};

struct Hashes {
    QByteArray md5Hex;
    QByteArray sha256Hex;
    qint64 bytes = 0;
};

std::optional<Hashes> hashFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
    QCryptographicHash md5(QCryptographicHash::Md5), sha256(QCryptographicHash::Sha256);
    Hashes out;
    QByteArray buf(64 * 1024, Qt::Uninitialized);
    for (;;) {
        const qint64 n = file.read(buf.data(), buf.size());
        if (n < 0) return std::nullopt;
        if (n == 0) break;
        md5.addData(QByteArrayView(buf.constData(), n));
        sha256.addData(QByteArrayView(buf.constData(), n));
        out.bytes += n;
        if (isCancelled()) return std::nullopt;
    }
    out.md5Hex = md5.result().toHex().toLower();
    out.sha256Hex = sha256.result().toHex().toLower();
    return out;
}

std::optional<qint64> parseInt64Field(const QJsonValue& value) {
    if (value.isString()) {
        bool ok = false;
        const qint64 n = value.toString().toLongLong(&ok);
        return ok && n >= 0 ? std::optional<qint64>(n) : std::nullopt;
    }
    if (value.isDouble()) {
        const double d = value.toDouble(-1);
        if (d >= 0 && d <= double(std::numeric_limits<qint64>::max()) && d == double(qint64(d)))
            return qint64(d);
    }
    return std::nullopt;
}

QString parseVersionField(const QJsonValue& value) {
    if (value.isString()) return value.toString().trimmed();
    if (value.isDouble()) {
        const double d = value.toDouble(-1);
        if (d >= 0 && d == double(qint64(d))) return QString::number(qint64(d));
    }
    return {};
}

QString encodePathSegment(const QString& segment) {
    return QString::fromLatin1(QUrl::toPercentEncoding(segment));
}

QString fileWebViewLink(const QJsonObject& fileObj) {
    const auto link = fileObj["webViewLink"].toString().trimmed();
    if (!link.isEmpty()) {
        const QUrl url(link, QUrl::StrictMode);
        if (url.isValid() && (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http")))
            return link;
    }
    const auto id = fileObj["id"].toString();
    if (id.isEmpty()) return {};
    const auto rk = fileObj["resourceKey"].toString();
    QString url = QStringLiteral("https://drive.google.com/file/d/") + encodePathSegment(id) + QStringLiteral("/view?usp=sharing");
    if (!rk.isEmpty()) url += QStringLiteral("&resourcekey=") + QString::fromLatin1(QUrl::toPercentEncoding(rk));
    return url;
}

std::optional<OAuthClient> resolveOAuthClient(const QString& oauthClientJson, bool allowLoopback, Error& error) {
    if (!oauthClientJson.trimmed().isEmpty()) {
        return parseOAuthClientJson(oauthClientJson, allowLoopback, &error);
    }
    QString builtInId = QString::fromUtf8(PUTGD_GDRIVE_OAUTH_CLIENT_ID).trimmed();
    QString builtInSecret = QString::fromUtf8(PUTGD_GDRIVE_OAUTH_CLIENT_SECRET).trimmed();
    if (!builtInId.isEmpty() && !builtInSecret.isEmpty()) {
        return OAuthClient{std::move(builtInId), std::move(builtInSecret), defaultAuthUri, defaultTokenUri, defaultRevokeUri};
    }
    cleanse(builtInId);
    cleanse(builtInSecret);
    error = {QStringLiteral("gdrive_client_required"),
             putgd::strings::storage::gdrive::add_a_google_oauth_desktop(),
             {}};
    return std::nullopt;
}

Response performHttp(QNetworkAccessManager& nam, const QByteArray& verb, const QUrl& url,
                     const QList<QPair<QByteArray, QByteArray>>& headers, QIODevice* bodyDevice,
                     qint64 contentLength, int timeoutMs,
                     std::function<void(qint64, qint64)> uploadProgress = {},
                     bool allowSafeRedirects = false) {
    Response out;
    if (isCancelled()) { out.aborted = true; return out; }

    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     allowSafeRedirects ? QNetworkRequest::NoLessSafeRedirectPolicy : QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::Http2AllowedAttribute, true);
    req.setHeader(QNetworkRequest::UserAgentHeader, QByteArray("put.gd/") + QByteArray(putgd::buildVersion()));
    for (const auto& [k, v] : headers) req.setRawHeader(k, v);
    if (contentLength >= 0) req.setHeader(QNetworkRequest::ContentLengthHeader, contentLength);

    QNetworkReply* reply = nullptr;
    if (verb == "GET") reply = nam.get(req);
    else if (verb == "POST") reply = bodyDevice ? nam.post(req, bodyDevice) : nam.post(req, QByteArray());
    else if (verb == "PUT") reply = bodyDevice ? nam.put(req, bodyDevice) : nam.put(req, QByteArray());
    else if (verb == "DELETE") reply = nam.deleteResource(req);
    else reply = nam.sendCustomRequest(req, verb, bodyDevice);

    QEventLoop loop;
    QTimer deadline;
    deadline.setSingleShot(true);
    QTimer poll;
    poll.setInterval(50);

    bool timedOut = false;
    bool overflow = false;
    QByteArray responseBody;

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
        const QByteArray chunk = reply->readAll();
        if (responseBody.size() + chunk.size() > maximumResponseBytes) {
            overflow = true;
            reply->abort();
            return;
        }
        responseBody.append(chunk);
    });
    if (uploadProgress) {
        QObject::connect(reply, &QNetworkReply::uploadProgress, &loop, [&](qint64 sent, qint64 total) {
            deadline.start(qMax(15000, timeoutMs));
            uploadProgress(sent, total);
        });
    }
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&deadline, &QTimer::timeout, &loop, [&] {
        timedOut = true;
        reply->abort();
    });
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (isCancelled()) {
            out.aborted = true;
            reply->abort();
        }
    });

    deadline.start(qMax(5000, timeoutMs));
    poll.start();
    if (!reply->isFinished()) loop.exec();
    poll.stop();
    deadline.stop();

    if (!overflow) responseBody.append(reply->readAll());
    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.location = QString::fromUtf8(reply->rawHeader("Location"));
    out.range = QString::fromUtf8(reply->rawHeader("Range"));
    out.finalUrl = reply->url();
    out.body = responseBody;

    if (overflow) {
        out.transport = true;
        out.detail = putgd::strings::storage::common::response_exceeded_size_limit();
    } else if (out.aborted) {
        out.detail = putgd::strings::storage::common::cancelled();
    } else if (timedOut) {
        out.transport = true;
        out.detail = putgd::strings::storage::common::request_timed_out();
    } else if (out.status == 0) {
        out.transport = true;
        out.detail = reply->errorString();
    }

    if (!out.body.isEmpty() && out.body.trimmed().startsWith('{')) {
        QJsonParseError pe;
        const auto doc = QJsonDocument::fromJson(out.body, &pe);
        if (pe.error == QJsonParseError::NoError && doc.isObject()) out.json = doc.object();
    }
    reply->deleteLater();
    return out;
}

Error mapApiError(const Response& r, const QString& fallbackCode, const QString& fallbackMessage) {
    if (r.aborted) return stoppedError();
    if (r.transport)
        return {QStringLiteral("gdrive_transport_unknown"),
                putgd::strings::storage::gdrive_worker_main::couldnt_reach_google_drive_check(),
                {{"httpStatus", r.status}}};
    const QString reason = r.reason();
    QJsonObject details{{"httpStatus", r.status}};
    if (!reason.isEmpty()) details["reason"] = reason;
    if (r.status == 401)
        return {QStringLiteral("gdrive_auth_failed"),
                putgd::strings::storage::gdrive_worker_main::google_drive_sign_in_expired(),
                details};
    if (r.status == 403) {
        if (reason == QLatin1String("storageQuotaExceeded"))
            return {QStringLiteral("gdrive_quota_exceeded"),
                    putgd::strings::storage::gdrive_worker_main::google_drive_storage_quota_is(),
                    details};
        if (reason == QLatin1String("rateLimitExceeded") || reason == QLatin1String("userRateLimitExceeded"))
            return {QStringLiteral("gdrive_rate_limited"),
                    putgd::strings::storage::gdrive_worker_main::google_drive_rate_limit_reached(),
                    details};
        return {QStringLiteral("gdrive_permission_denied"),
                putgd::strings::storage::gdrive_worker_main::google_drive_refused_action_the(),
                details};
    }
    if (r.status == 404)
        return {QStringLiteral("gdrive_not_found"),
                putgd::strings::storage::gdrive_worker_main::the_google_drive_file_folder(),
                details};
    if (r.status == 429)
        return {QStringLiteral("gdrive_rate_limited"),
                putgd::strings::storage::gdrive_worker_main::google_drive_rate_limit_reached(),
                details};
    return {fallbackCode, fallbackMessage, details};
}

QByteArray formEncode(const QList<QPair<QString, QString>>& fields) {
    QByteArray out;
    for (int i = 0; i < fields.size(); ++i) {
        if (i > 0) out.append('&');
        out.append(QUrl::toPercentEncoding(fields[i].first));
        out.append('=');
        out.append(QUrl::toPercentEncoding(fields[i].second));
    }
    return out;
}

bool scopeContainsDriveFile(const QString& scopeText) {
    const auto scopes = scopeText.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return scopes.contains(driveFileScope);
}

QJsonObject sessionJsonForProvider(const OAuthSession& s) {
    return {{"refreshToken", s.refreshToken},
            {"accessToken", s.accessToken},
            {"expiresAt", double(s.expiresAt)},
            {"clientId", s.clientId},
            {"tokenUri", s.tokenUri},
            {"revokeUri", s.revokeUri},
            {"accountId", s.accountId},
            {"accountEmail", s.accountEmail},
            {"accountName", s.accountName},
            {"apiOrigin", s.apiOrigin}};
}

bool refreshAccessToken(QNetworkAccessManager& nam, const OAuthClient& client, OAuthSession& session,
                        int timeoutMs, Error& error) {
    QByteArray form = formEncode({
        {QStringLiteral("client_id"), client.clientId},
        {QStringLiteral("client_secret"), client.clientSecret},
        {QStringLiteral("refresh_token"), session.refreshToken},
        {QStringLiteral("grant_type"), QStringLiteral("refresh_token")}});
    OneShot body(form);
    body.open(QIODevice::ReadOnly);
    const Response r = performHttp(nam, "POST", QUrl(session.tokenUri, QUrl::StrictMode),
                                   {{"Content-Type", "application/x-www-form-urlencoded"}},
                                   &body, form.size(), timeoutMs);
    cleanse(form);
    if (r.aborted) { error = stoppedError(); return false; }
    if (r.transport) {
        error = {QStringLiteral("gdrive_transport_unknown"),
                 putgd::strings::storage::gdrive_worker_main::couldnt_reach_googles_token_service(),
                 {}};
        return false;
    }
    if (!r.ok()) {
        const QString errCode = r.json["error"].toString();
        if (errCode == QLatin1String("invalid_grant") || errCode == QLatin1String("unauthorized_client") || r.status == 400 || r.status == 401) {
            error = {QStringLiteral("gdrive_auth_failed"),
                     putgd::strings::storage::gdrive_worker_main::google_drive_sign_in_expired(),
                     {{"httpStatus", r.status}, {"reason", errCode}}};
        } else {
            error = {QStringLiteral("gdrive_token_refresh_failed"),
                     putgd::strings::storage::gdrive_worker_main::couldnt_refresh_google_drive_sign(),
                     {{"httpStatus", r.status}}};
        }
        return false;
    }
    const QString newAccess = r.json["access_token"].toString();
    if (newAccess.isEmpty()) {
        error = {QStringLiteral("gdrive_protocol"),
                 putgd::strings::storage::gdrive_worker_main::googles_token_service_returned_no(), {}};
        return false;
    }
    if (r.json["scope"].isString() && !r.json["scope"].toString().trimmed().isEmpty() &&
        !scopeContainsDriveFile(r.json["scope"].toString())) {
        error = {QStringLiteral("gdrive_auth_failed"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_access_scope_was(), {}};
        return false;
    }
    const qint64 expiresIn = qMax<qint64>(60, parseInt64Field(r.json["expires_in"]).value_or(3600));
    session.accessToken = newAccess;
    session.expiresAt = QDateTime::currentSecsSinceEpoch() + expiresIn;
    const QString rotatedRefresh = r.json["refresh_token"].toString();
    if (!rotatedRefresh.isEmpty()) session.refreshToken = rotatedRefresh;
    return true;
}

class NoCookies final : public QNetworkCookieJar {
public:
    bool setCookiesFromUrl(const QList<QNetworkCookie>&, const QUrl&) override { return false; }
};

// Helper for authenticated Drive API requests. On HTTP 401, records authExpired so
// GDriveProvider performs a single serialized refresh under its per-credential mutex
// and retries once, rather than refreshing independently inside the worker.
struct DriveClient {
    explicit DriveClient(QNetworkAccessManager& manager) : nam(manager) {}
    QNetworkAccessManager& nam;
    QJsonObject settings;
    OAuthClient client;
    OAuthSession session;
    bool sessionUpdated = false;
    bool authExpired = false;
    bool mutationStarted = false;
    int connectTimeoutMs = 10000;
    int requestTimeoutMs = 600000;

    QString apiBase() const { return canonicalApiUrl(settings); }

    Response request(const QByteArray& verb, const QUrl& url,
                     QList<QPair<QByteArray, QByteArray>> headers = {},
                     const QByteArray* smallBody = nullptr, int timeoutOverrideMs = 0) {
        const int timeout = timeoutOverrideMs > 0 ? timeoutOverrideMs : qMin(requestTimeoutMs, 60000);
        auto h = headers;
        h.append({"Authorization", QByteArray("Bearer ") + session.accessToken.toUtf8()});
        Response r;
        if (smallBody) {
            OneShot dev(*smallBody);
            dev.open(QIODevice::ReadOnly);
            r = performHttp(nam, verb, url, h, &dev, smallBody->size(), timeout);
        } else {
            r = performHttp(nam, verb, url, h, nullptr, -1, timeout);
        }
        if (r.status == 401 && !isCancelled()) authExpired = true;
        return r;
    }
};

struct AccountInfo {
    QString accountId;
    QString accountName;
    QString accountEmail;
};

std::optional<AccountInfo> fetchAbout(DriveClient& dc, Error& error) {
    QUrl url(dc.apiBase() + QStringLiteral("/drive/v3/about"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("fields"), QStringLiteral("user(displayName,emailAddress,permissionId)"));
    url.setQuery(q);
    const Response r = dc.request("GET", url, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("gdrive_about_failed"),
                            putgd::strings::storage::gdrive_worker_main::couldnt_read_google_drive_account());
        return std::nullopt;
    }
    const auto user = r.json["user"].toObject();
    AccountInfo info;
    info.accountEmail = user["emailAddress"].toString().trimmed();
    info.accountName = user["displayName"].toString().trimmed();
    if (info.accountName.isEmpty()) info.accountName = info.accountEmail;
    info.accountId = user["permissionId"].toString().trimmed();
    if (info.accountId.isEmpty()) info.accountId = info.accountEmail;
    if (info.accountId.isEmpty()) {
        error = {QStringLiteral("gdrive_protocol"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_returned_no_account(), {}};
        return std::nullopt;
    }
    return info;
}

QJsonArray listAccessibleFolders(DriveClient& dc, Error& error) {
    QJsonArray folders;
    QString pageToken;
    for (int page = 0; page < maxListPages && folders.size() < maxFoldersReturned; ++page) {
        if (isCancelled()) { error = stoppedError(); return {}; }
        QUrl url(dc.apiBase() + QStringLiteral("/drive/v3/files"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("q"),
                       QStringLiteral("mimeType = '%1' and trashed = false").arg(folderMimeType));
        q.addQueryItem(QStringLiteral("fields"), QStringLiteral("nextPageToken,files(id,name,parents)"));
        q.addQueryItem(QStringLiteral("orderBy"), QStringLiteral("name"));
        q.addQueryItem(QStringLiteral("pageSize"), QStringLiteral("100"));
        q.addQueryItem(QStringLiteral("spaces"), QStringLiteral("drive"));
        if (!pageToken.isEmpty()) q.addQueryItem(QStringLiteral("pageToken"), pageToken);
        url.setQuery(q);

        const Response r = dc.request("GET", url, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
        if (!r.ok()) {
            error = mapApiError(r, QStringLiteral("gdrive_list_failed"),
                                putgd::strings::storage::gdrive_worker_main::couldnt_list_google_drive_folders());
            return {};
        }
        for (const auto& val : r.json["files"].toArray()) {
            const auto f = val.toObject();
            const auto id = f["id"].toString();
            const auto name = f["name"].toString();
            if (id.isEmpty() || name.isEmpty() || !validFolderId(id)) continue;
            folders.append(QJsonObject{{"id", id}, {"name", name}});
            if (folders.size() >= maxFoldersReturned) break;
        }
        pageToken = r.json["nextPageToken"].toString();
        if (pageToken.isEmpty()) break;
    }
    return folders;
}

// Verifies the configured folder is selected and usable.
// Under drive.file scope, GET /drive/v3/files/root returns 404 because the app didn't create root,
// so "root" is accepted directly without calling files.get("root").
bool verifyFolder(DriveClient& dc, const QString& folderId, QString* liveFolderName, Error& error) {
    if (folderId.isEmpty()) {
        error = {QStringLiteral("gdrive_folder_required"),
                 putgd::strings::storage::gdrive_worker_main::choose_an_upload_folder_create(), {}};
        return false;
    }
    if (folderId == rootFolderId) {
        if (liveFolderName) *liveFolderName = putgd::strings::storage::gdrive_worker_main::my_drive_root();
        return true;
    }
    QUrl url(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(folderId));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("fields"), QStringLiteral("id,name,mimeType,trashed"));
    url.setQuery(q);
    const Response r = dc.request("GET", url, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
    if (r.status == 404) {
        error = {QStringLiteral("gdrive_folder_unavailable"),
                 putgd::strings::storage::gdrive_worker_main::the_selected_google_drive_folder(),
                 {{"folderId", folderId}}};
        return false;
    }
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("gdrive_folder_check_failed"),
                            putgd::strings::storage::gdrive_worker_main::couldnt_check_the_selected_google());
        return false;
    }
    if (r.json["trashed"].toBool() || r.json["mimeType"].toString() != folderMimeType) {
        error = {QStringLiteral("gdrive_folder_unavailable"),
                 putgd::strings::storage::gdrive_worker_main::the_selected_google_drive_folder_2(),
                 {{"folderId", folderId}}};
        return false;
    }
    if (liveFolderName) *liveFolderName = r.json["name"].toString();
    return true;
}

bool findExistingByName(DriveClient& dc, const QString& folderId, const QString& name,
                        QJsonObject& foundOut, Error& error) {
    foundOut = {};
    QString pageToken;
    for (int page = 0; page < maxListPages; ++page) {
        if (isCancelled()) { error = stoppedError(); return false; }
        QUrl url(dc.apiBase() + QStringLiteral("/drive/v3/files"));
        QUrlQuery q;
        const QString query = QStringLiteral("name = '%1' and '%2' in parents and trashed = false and mimeType != '%3'")
                                  .arg(escapeQueryString(name), escapeQueryString(folderId), folderMimeType);
        q.addQueryItem(QStringLiteral("q"), query);
        q.addQueryItem(QStringLiteral("fields"), QStringLiteral("nextPageToken,files(%1)").arg(fileMetaFields));
        q.addQueryItem(QStringLiteral("pageSize"), QStringLiteral("100"));
        q.addQueryItem(QStringLiteral("spaces"), QStringLiteral("drive"));
        if (!pageToken.isEmpty()) q.addQueryItem(QStringLiteral("pageToken"), pageToken);
        url.setQuery(q);

        const Response r = dc.request("GET", url, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
        if (!r.ok()) {
            error = mapApiError(r, QStringLiteral("gdrive_name_check_failed"),
                                putgd::strings::storage::gdrive_worker_main::couldnt_check_whether_a_file());
            return false;
        }
        const auto files = r.json["files"].toArray();
        for (const auto& v : files) {
            const auto o = v.toObject();
            if (!o["trashed"].toBool() && o["name"].toString() == name) {
                foundOut = o;
                return true;
            }
        }
        pageToken = r.json["nextPageToken"].toString();
        if (pageToken.isEmpty()) return true;
    }
    error = {QStringLiteral("gdrive_name_check_failed"),
             putgd::strings::storage::gdrive_worker_main::google_drive_returned_too_many(), {}};
    return false;
}

std::optional<StorageReceipt> buildReceipt(const Destination& destination, const QJsonObject& fileObj,
                                           const QString& expectedName, const QString& folderId,
                                           const QString& accountId, const QString& publicationId,
                                           qint64 expectedBytes, const QByteArray& expectedMd5Hex,
                                           const QByteArray& sha256Hex, Error& error) {
    const QString fileId = fileObj["id"].toString();
    const QString returnedName = fileObj["name"].toString();
    const auto parsedSize = parseInt64Field(fileObj["size"]);
    const QString version = parseVersionField(fileObj["version"]);
    const QString headRev = fileObj["headRevisionId"].toString().trimmed();
    const QString md5 = fileObj["md5Checksum"].toString().toLower();
    const QString returnedPub = fileObj["appProperties"].toObject()[publicationPropertyKey].toString();
    const bool trashed = fileObj["trashed"].toBool();

    if (fileId.isEmpty() || returnedName != expectedName || !parsedSize || *parsedSize != expectedBytes ||
        version.isEmpty() || trashed || returnedPub != publicationId) {
        error = {QStringLiteral("gdrive_protocol"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_returned_an_unexpected(), {}};
        return std::nullopt;
    }
    if (!expectedMd5Hex.isEmpty()) {
        if (md5.isEmpty() || md5.toLatin1() != expectedMd5Hex) {
            error = {QStringLiteral("gdrive_checksum_mismatch"),
                     putgd::strings::storage::gdrive_worker_main::google_drive_reported_a_different(), {}};
            return std::nullopt;
        }
    }

    // Use headRevisionId (which changes only on binary content revisions, unlike Drive's
    // metadata `version` counter which increments on permissions.create / permissions.delete)
    // as the content-level concurrency token, falling back to md5Checksum or version.
    const QString contentToken = !headRev.isEmpty() ? headRev : (!md5.isEmpty() ? md5 : version);

    StorageReceipt receipt;
    receipt.schemaVersion = 1;
    receipt.destination = destination;
    receipt.publicationId = publicationId;
    receipt.concurrencyToken = contentToken;
    receipt.directUrl = QString(); // Two-step sharing populates directUrl only when a share link is created.
    QJsonObject ref{
        {"fileId", fileId},
        {"name", returnedName},
        {"folderId", folderId},
        {"accountId", accountId},
        {"size", double(*parsedSize)},
        {"version", version},
        {"md5Checksum", md5},
        {"webViewLink", fileWebViewLink(fileObj)}};
    if (!headRev.isEmpty()) ref["headRevisionId"] = headRev;
    if (!sha256Hex.isEmpty()) ref["sha256"] = QString::fromLatin1(sha256Hex);
    if (!fileObj["resourceKey"].toString().isEmpty()) ref["resourceKey"] = fileObj["resourceKey"].toString();
    receipt.objectReference = ref;
    return receipt;
}

bool liveFileMatchesReceipt(const QJsonObject& fileObj, const StorageReceipt& receipt) {
    if (fileObj["trashed"].toBool()) return false;
    const auto ref = receipt.objectReference;
    if (fileObj["id"].toString() != ref["fileId"].toString()) return false;
    const auto pub = fileObj["appProperties"].toObject()[publicationPropertyKey].toString();
    if (pub.isEmpty() || pub != receipt.publicationId) return false;
    const auto expectedSize = parseInt64Field(ref["size"]);
    const auto liveSize = parseInt64Field(fileObj["size"]);
    if (!expectedSize || !liveSize || *liveSize != *expectedSize) return false;
    const auto expectedMd5 = ref["md5Checksum"].toString().toLower();
    const auto liveMd5 = fileObj["md5Checksum"].toString().toLower();
    if (expectedMd5.isEmpty() || liveMd5 != expectedMd5) return false;
    const auto expectedRev = ref["headRevisionId"].toString().trimmed();
    if (!expectedRev.isEmpty()) {
        const auto liveRev = fileObj["headRevisionId"].toString().trimmed();
        if (liveRev.isEmpty() || liveRev != expectedRev) return false;
    }
    return true;
}

// Parses Range header ("bytes=0-1048575") returned with HTTP 308 Resume Incomplete.
// Absent Range means 0 bytes confirmed; malformed Range returns std::nullopt.
std::optional<qint64> parseRangeConfirmedBytes(const QString& rangeHeader, qint64 totalBytes) {
    const QString trimmed = rangeHeader.trimmed();
    if (trimmed.isEmpty()) return qint64(0);
    static const QRegularExpression re(QStringLiteral("\\Abytes=0-(\\d+)\\z"), QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(trimmed);
    if (!m.hasMatch()) return std::nullopt;
    bool ok = false;
    const qint64 lastByte = m.captured(1).toLongLong(&ok);
    if (!ok || lastByte < 0 || lastByte >= totalBytes) return std::nullopt;
    if (lastByte == std::numeric_limits<qint64>::max()) return std::nullopt;
    return lastByte + 1;
}

bool abortResumableSession(DriveClient& dc, const QString& uploadUri) {
    if (!validUploadUri(uploadUri, dc.settings)) return false;
    CancelShield shield;
    const Response r = dc.request("DELETE", QUrl(uploadUri, QUrl::StrictMode), {}, nullptr, 15000);
    return r.ok() || r.status == 404 || r.status == 410 || r.status == 499;
}

// =========================================================================
// RFC 8252 Loopback Browser OAuth2 Sign-In
// =========================================================================
void sendHttpHtml(QTcpSocket* socket, int status, const QByteArray& reason, const QByteArray& htmlBody) {
    QByteArray resp;
    resp.append("HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\n");
    resp.append("Content-Type: text/html; charset=utf-8\r\n");
    resp.append("Content-Length: " + QByteArray::number(htmlBody.size()) + "\r\n");
    resp.append("Cache-Control: no-store\r\n");
    resp.append("Referrer-Policy: no-referrer\r\n");
    resp.append("Content-Security-Policy: default-src 'none'\r\n");
    resp.append("Connection: close\r\n\r\n");
    resp.append(htmlBody);
    socket->write(resp);
    socket->flush();
    socket->waitForBytesWritten(2000);
    socket->disconnectFromHost();
}

QByteArray minimalHtmlPage(const QString& title, const QString& heading, const QString& body) {
    const QString html = QStringLiteral(
        "<!doctype html><html><head><meta charset=\"utf-8\"><title>%1</title></head>"
        "<body style=\"font-family:system-ui,sans-serif;max-width:460px;margin:48px auto;padding:0 16px;color:#1f2328\">"
        "<h2 style=\"font-size:18px;margin-bottom:8px\">%2</h2><p style=\"color:#59636e\">%3</p></body></html>")
        .arg(title.toHtmlEscaped(), heading.toHtmlEscaped(), body.toHtmlEscaped());
    return html.toUtf8();
}

QJsonObject handleSignIn(const QJsonObject& request, Error& error, bool& uncertain) {
    uncertain = false;
    const auto destination = Destination::fromJson(request["destination"].toObject());
    if (auto e = validateSettings(destination.settings)) { error = e; return {}; }

    const bool allowLoopback = isLoopbackUrl(destination.settings["apiUrl"].toString());
    auto clientOpt = resolveOAuthClient(request["credentials"].toObject()[oauthClientKey()].toString(), allowLoopback, error);
    if (!clientOpt) return {};
    OAuthClient client = std::move(*clientOpt);
    struct ClientWipe { OAuthClient& c; ~ClientWipe() { cleanseClient(c); } } wipeClient{client};

    auto verifierOpt = randomBase64Url(32);
    auto stateOpt = randomBase64Url(32);
    if (!verifierOpt || !stateOpt) {
        error = {QStringLiteral("gdrive_crypto_failed"), putgd::strings::storage::common::couldnt_generate_secure_oauth_sign(), {}};
        return {};
    }
    QString codeVerifier = std::move(*verifierOpt);
    QString expectedState = std::move(*stateOpt);
    struct ParamWipe { QString& v; QString& s; ~ParamWipe() { cleanse(v); cleanse(s); } } wipeParams{codeVerifier, expectedState};

    const QString codeChallenge = computePkceChallengeS256(codeVerifier);

    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0)) {
        error = {QStringLiteral("gdrive_loopback_failed"),
                 putgd::strings::storage::gdrive_worker_main::couldnt_open_a_local_callback(), {}};
        return {};
    }
    const quint16 port = server.serverPort();
    const QString redirectUri = QStringLiteral("http://127.0.0.1:%1/callback").arg(port);
    const QByteArray expectedHostIp = QStringLiteral("127.0.0.1:%1").arg(port).toLatin1();
    const QByteArray expectedHostLocal = QStringLiteral("localhost:%1").arg(port).toLatin1();

    QUrl authUrl(client.authUri, QUrl::StrictMode);
    QUrlQuery authQuery;
    authQuery.addQueryItem(QStringLiteral("client_id"), client.clientId);
    authQuery.addQueryItem(QStringLiteral("redirect_uri"), redirectUri);
    authQuery.addQueryItem(QStringLiteral("response_type"), QStringLiteral("code"));
    authQuery.addQueryItem(QStringLiteral("scope"), driveFileScope);
    authQuery.addQueryItem(QStringLiteral("access_type"), QStringLiteral("offline"));
    authQuery.addQueryItem(QStringLiteral("prompt"), QStringLiteral("consent"));
    authQuery.addQueryItem(QStringLiteral("code_challenge"), codeChallenge);
    authQuery.addQueryItem(QStringLiteral("code_challenge_method"), QStringLiteral("S256"));
    authQuery.addQueryItem(QStringLiteral("state"), expectedState);
    authUrl.setQuery(authQuery);

    if (!authUrlAllowed(authUrl, destination.settings)) {
        error = {QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::generated_google_sign_in_url(), {}};
        return {};
    }

    stdio.emitLine({{"event", QStringLiteral("signIn")}, {"url", authUrl.toString(QUrl::FullyEncoded)}});

    QString authCode;
    QString oauthError;
    bool gotValidCallback = false;
    int requestCount = 0;

    QElapsedTimer totalTimer;
    totalTimer.start();

    while (!gotValidCallback) {
        if (isCancelled()) {
            server.close();
            error = {QStringLiteral("gdrive_signin_cancelled"), putgd::strings::storage::common::sign_in_cancelled(), {}};
            return {};
        }
        if (totalTimer.elapsed() >= signInTimeoutMs) {
            server.close();
            error = {QStringLiteral("gdrive_signin_timeout"),
                     putgd::strings::storage::gdrive_worker_main::google_sign_in_timed_out(), {}};
            return {};
        }
        if (!server.waitForNewConnection(100)) continue;
        while (server.hasPendingConnections()) {
            std::unique_ptr<QTcpSocket> sock(server.nextPendingConnection());
            if (!sock) continue;
            if (++requestCount > maxLoopbackRequests) {
                sendHttpHtml(sock.get(), 429, "Too Many Requests",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::too_many_requests_2(),
                                             putgd::strings::storage::common::please_restart_sign_in_in()));
                server.close();
                error = {QStringLiteral("gdrive_signin_failed"),
                         putgd::strings::storage::gdrive_worker_main::too_many_unexpected_callback_requests(), {}};
                return {};
            }

            QByteArray rawReq;
            QElapsedTimer readClock;
            readClock.start();
            while (!rawReq.contains("\r\n\r\n") && rawReq.size() < maxLoopbackHeaderBytes && readClock.elapsed() < 5000) {
                if (sock->bytesAvailable() > 0 || sock->waitForReadyRead(100)) {
                    rawReq.append(sock->read(maxLoopbackHeaderBytes - rawReq.size()));
                }
                if (sock->state() != QAbstractSocket::ConnectedState || isCancelled()) break;
            }
            const int headerEnd = rawReq.indexOf("\r\n\r\n");
            if (headerEnd < 0) {
                sendHttpHtml(sock.get(), 400, "Bad Request",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::invalid_request(),
                                             putgd::strings::storage::common::to_put_gd_to_finish()));
                continue;
            }
            const QList<QByteArray> lines = rawReq.left(headerEnd).split('\n');
            if (lines.isEmpty()) {
                sendHttpHtml(sock.get(), 400, "Bad Request",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::invalid_request(),
                                             putgd::strings::storage::common::to_put_gd_to_finish()));
                continue;
            }
            const QList<QByteArray> parts = lines.first().trimmed().split(' ');
            if (parts.size() != 3 || !parts[2].startsWith("HTTP/1.")) {
                sendHttpHtml(sock.get(), 400, "Bad Request",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::invalid_request(),
                                             putgd::strings::storage::common::to_put_gd_to_finish()));
                continue;
            }
            if (parts[0] != "GET") {
                sendHttpHtml(sock.get(), 405, "Method Not Allowed",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::method_not_allowed(),
                                             putgd::strings::storage::common::to_put_gd_to_finish()));
                continue;
            }

            // Validate Host header strictly against our loopback listener.
            QByteArray hostHeader;
            int hostCount = 0;
            for (int i = 1; i < lines.size(); ++i) {
                const QByteArray line = lines[i].trimmed();
                const int colon = line.indexOf(':');
                if (colon > 0 && line.left(colon).trimmed().compare("Host", Qt::CaseInsensitive) == 0) {
                    hostHeader = line.mid(colon + 1).trimmed().toLower();
                    ++hostCount;
                }
            }
            if (hostCount != 1 || (hostHeader != expectedHostIp && hostHeader != expectedHostLocal)) {
                sendHttpHtml(sock.get(), 400, "Bad Request",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::invalid_host(),
                                             putgd::strings::storage::common::to_put_gd_to_finish()));
                continue;
            }

            const QUrl reqUrl(QStringLiteral("http://127.0.0.1") + QString::fromUtf8(parts[1]), QUrl::StrictMode);
            if (!reqUrl.isValid() || reqUrl.path() != QLatin1String("/callback")) {
                sendHttpHtml(sock.get(), 404, "Not Found",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::not_found(),
                                             putgd::strings::storage::common::to_put_gd_to_finish()));
                continue;
            }

            // Reject duplicate state, code, or error query parameters.
            const auto items = QUrlQuery(reqUrl).queryItems(QUrl::FullyDecoded);
            int stateCount = 0, codeCount = 0, errCount = 0;
            QString gotState, gotCode, gotErr;
            for (const auto& [k, v] : items) {
                if (k == QLatin1String("state")) { ++stateCount; gotState = v; }
                else if (k == QLatin1String("code")) { ++codeCount; gotCode = v; }
                else if (k == QLatin1String("error")) { ++errCount; gotErr = v; }
            }
            if (stateCount != 1 || codeCount > 1 || errCount > 1 ||
                !constantTimeEquals(gotState.toUtf8(), expectedState.toUtf8())) {
                // Keep listener alive on invalid state / stray local probes (RFC 8252).
                sendHttpHtml(sock.get(), 400, "Bad Request",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::sign_in_check_failed(),
                                             putgd::strings::storage::common::sign_in_link_didnt_match()));
                continue;
            }

            // Valid single-use callback received: close listener immediately.
            server.close();
            gotValidCallback = true;

            if (errCount == 1 && !gotErr.isEmpty()) {
                oauthError = gotErr;
                sendHttpHtml(sock.get(), 200, "OK",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::sign_in_not_completed(),
                                             putgd::strings::storage::gdrive_worker_main::google_sign_in_was_cancelled()));
                break;
            }
            if (codeCount != 1 || gotCode.isEmpty()) {
                oauthError = QStringLiteral("missing_code");
                sendHttpHtml(sock.get(), 400, "Bad Request",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::sign_in_incomplete(),
                                             putgd::strings::storage::gdrive_worker_main::google_didnt_an_authorization_code()));
                break;
            }

            authCode = gotCode;
            sendHttpHtml(sock.get(), 200, "OK",
                         minimalHtmlPage(putgd::strings::storage::common::in_to_put_gd(),
                                         putgd::strings::storage::common::in_to_put_gd(),
                                         putgd::strings::storage::common::in_to_put_gd_you()));
            break;
        }
    }

    if (!oauthError.isEmpty()) {
        if (oauthError == QLatin1String("access_denied")) {
            error = {QStringLiteral("gdrive_signin_denied"),
                     putgd::strings::storage::gdrive_worker_main::google_sign_in_was_cancelled_2(), {}};
        } else {
            error = {QStringLiteral("gdrive_signin_failed"),
                     putgd::strings::storage::gdrive_worker_main::google_sign_in_didnt_complete(), {{"reason", oauthError}}};
        }
        return {};
    }

    // Exchange authorization code + PKCE code_verifier for OAuth tokens.
    QNetworkAccessManager signInNam;
    signInNam.setCookieJar(new NoCookies);
    DriveClient dc(signInNam);
    dc.settings = destination.settings;
    dc.client = client;
    dc.connectTimeoutMs = destination.settings["connectTimeoutMs"].toInt(10000);
    dc.requestTimeoutMs = destination.settings["requestTimeoutMs"].toInt(600000);

    QByteArray form = formEncode({
        {QStringLiteral("code"), authCode},
        {QStringLiteral("client_id"), client.clientId},
        {QStringLiteral("client_secret"), client.clientSecret},
        {QStringLiteral("redirect_uri"), redirectUri},
        {QStringLiteral("grant_type"), QStringLiteral("authorization_code")},
        {QStringLiteral("code_verifier"), codeVerifier}});
    cleanse(authCode);

    OneShot tokenBody(form);
    tokenBody.open(QIODevice::ReadOnly);
    const Response tokResp = performHttp(dc.nam, "POST", QUrl(client.tokenUri, QUrl::StrictMode),
                                         {{"Content-Type", "application/x-www-form-urlencoded"}},
                                         &tokenBody, form.size(), qMax(20000, dc.connectTimeoutMs));
    cleanse(form);

    if (tokResp.aborted) {
        error = {QStringLiteral("gdrive_signin_cancelled"), putgd::strings::storage::common::sign_in_cancelled(), {}};
        return {};
    }
    if (tokResp.transport || !tokResp.ok()) {
        error = {QStringLiteral("gdrive_token_exchange_failed"),
                 putgd::strings::storage::gdrive_worker_main::couldnt_exchange_the_google_authorization(),
                 {{"httpStatus", tokResp.status}, {"reason", tokResp.json["error"].toString()}}};
        return {};
    }

    const QString accessToken = tokResp.json["access_token"].toString();
    const QString refreshToken = tokResp.json["refresh_token"].toString();
    const QString grantedScope = tokResp.json["scope"].toString();
    const qint64 expiresIn = qMax<qint64>(60, parseInt64Field(tokResp.json["expires_in"]).value_or(3600));

    if (accessToken.isEmpty()) {
        error = {QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::google_returned_no_access_token(), {}};
        return {};
    }
    if (!grantedScope.trimmed().isEmpty() && !scopeContainsDriveFile(grantedScope)) {
        // Best-effort revoke if wrong scope was granted.
        CancelShield shield;
        QByteArray rev = formEncode({{QStringLiteral("token"), refreshToken.isEmpty() ? accessToken : refreshToken}});
        OneShot revDev(rev);
        revDev.open(QIODevice::ReadOnly);
        performHttp(dc.nam, "POST", QUrl(client.revokeUri, QUrl::StrictMode),
                    {{"Content-Type", "application/x-www-form-urlencoded"}}, &revDev, rev.size(), 10000);
        cleanse(rev);
        error = {QStringLiteral("gdrive_scope_missing"),
                 putgd::strings::storage::gdrive_worker_main::google_sign_in_didnt_grant(), {}};
        return {};
    }
    if (refreshToken.isEmpty()) {
        CancelShield shield;
        QByteArray rev = formEncode({{QStringLiteral("token"), accessToken}});
        OneShot revDev(rev);
        revDev.open(QIODevice::ReadOnly);
        performHttp(dc.nam, "POST", QUrl(client.revokeUri, QUrl::StrictMode),
                    {{"Content-Type", "application/x-www-form-urlencoded"}}, &revDev, rev.size(), 10000);
        cleanse(rev);
        error = {QStringLiteral("gdrive_missing_refresh_token"),
                 putgd::strings::storage::gdrive_worker_main::google_didnt_an_offline_refresh(), {}};
        return {};
    }

    dc.session.accessToken = accessToken;
    dc.session.refreshToken = refreshToken;
    dc.session.expiresAt = QDateTime::currentSecsSinceEpoch() + expiresIn;
    dc.session.clientId = client.clientId;
    dc.session.tokenUri = client.tokenUri;
    dc.session.revokeUri = client.revokeUri;
    dc.session.apiOrigin = canonicalApiUrl(destination.settings);
    struct SessionWipe { OAuthSession& s; ~SessionWipe() { cleanseSession(s); } } wipeSession{dc.session};

    const auto about = fetchAbout(dc, error);
    if (!about) return {{"session", sessionJsonForProvider(dc.session)}};

    dc.session.accountId = about->accountId;
    dc.session.accountEmail = about->accountEmail;
    dc.session.accountName = about->accountName;

    Error listErr;
    const QJsonArray folders = listAccessibleFolders(dc, listErr);

    return {{"accountId", about->accountId},
            {"accountName", about->accountName},
            {"accountEmail", about->accountEmail},
            {"folders", folders},
            {"session", sessionJsonForProvider(dc.session)}};
}

// =========================================================================
// Token Refresh & Sign Out
// =========================================================================
QJsonObject handleRefreshToken(const QJsonObject& request, Error& error) {
    const auto destination = Destination::fromJson(request["destination"].toObject());
    if (auto e = validateSettings(destination.settings)) { error = e; return {}; }
    const bool allowLoopback = isLoopbackUrl(destination.settings["apiUrl"].toString());
    auto clientOpt = resolveOAuthClient(request["credentials"].toObject()[oauthClientKey()].toString(), allowLoopback, error);
    if (!clientOpt) return {};
    auto sessionOpt = parseOAuthSessionJson(request["credentials"].toObject()[oauthSessionKey()].toString());
    if (!sessionOpt) {
        error = {QStringLiteral("credential_setup_required"), putgd::strings::storage::gdrive_worker_main::not_in_to_google_drive(), {}};
        return {};
    }
    OAuthClient client = std::move(*clientOpt);
    OAuthSession session = std::move(*sessionOpt);
    struct Wipe { OAuthClient& c; OAuthSession& s; ~Wipe() { cleanseClient(c); cleanseSession(s); } } wipe{client, session};

    QNetworkAccessManager nam;
    const int timeoutMs = qMax(15000, destination.settings["connectTimeoutMs"].toInt(10000));
    if (!refreshAccessToken(nam, client, session, timeoutMs, error)) return {};
    return {{"updatedSession", sessionJsonForProvider(session)}};
}

QJsonObject handleSignOut(const QJsonObject& request, Error& error) {
    const auto destination = Destination::fromJson(request["destination"].toObject());
    auto sessionOpt = parseOAuthSessionJson(request["credentials"].toObject()[oauthSessionKey()].toString());
    if (!sessionOpt) return {{"revoked", false}};
    OAuthSession session = std::move(*sessionOpt);
    struct Wipe { OAuthSession& s; ~Wipe() { cleanseSession(s); } } wipe{session};

    const QString revokeUri = session.revokeUri.isEmpty() ? defaultRevokeUri : session.revokeUri;
    const QUrl url(revokeUri, QUrl::StrictMode);
    if (!url.isValid()) return {{"revoked", false}};

    QNetworkAccessManager nam;
    QByteArray form = formEncode({{QStringLiteral("token"), session.refreshToken}});
    OneShot dev(form);
    dev.open(QIODevice::ReadOnly);
    const Response r = performHttp(nam, "POST", url, {{"Content-Type", "application/x-www-form-urlencoded"}},
                                   &dev, form.size(), 15000);
    cleanse(form);
    if (r.ok()) return {{"revoked", true}};
    // Google returns 400 {"error":"invalid_token"} when the token was already revoked.
    if (r.status == 400 && r.json["error"].toString() == QLatin1String("invalid_token")) return {{"revoked", true}};
    error = mapApiError(r, QStringLiteral("gdrive_revoke_failed"),
                        putgd::strings::storage::gdrive_worker_main::couldnt_revoke_google_drive_access());
    return {{"revoked", false}};
}

// =========================================================================
// Authenticated Drive Operations
// =========================================================================
bool initDriveClient(const QJsonObject& request, DriveClient& dc, Destination& destination, Error& error) {
    destination = Destination::fromJson(request["destination"].toObject());
    if (auto e = validateSettings(destination.settings)) { error = e; return false; }
    const bool allowLoopback = isLoopbackUrl(destination.settings["apiUrl"].toString());
    auto clientOpt = resolveOAuthClient(request["credentials"].toObject()[oauthClientKey()].toString(), allowLoopback, error);
    if (!clientOpt) return false;
    auto sessionOpt = parseOAuthSessionJson(request["credentials"].toObject()[oauthSessionKey()].toString());
    if (!sessionOpt) {
        error = {QStringLiteral("credential_setup_required"), putgd::strings::storage::gdrive_worker_main::not_in_to_google_drive(), {}};
        return false;
    }
    dc.settings = destination.settings;
    dc.client = std::move(*clientOpt);
    dc.session = std::move(*sessionOpt);
    dc.connectTimeoutMs = destination.settings["connectTimeoutMs"].toInt(10000);
    dc.requestTimeoutMs = destination.settings["requestTimeoutMs"].toInt(600000);
    return true;
}

QJsonObject attachUpdatedSession(const DriveClient& dc, QJsonObject out) {
    if (dc.sessionUpdated) out["updatedSession"] = sessionJsonForProvider(dc.session);
    if (dc.authExpired && !dc.mutationStarted) out["authExpired"] = true;
    return out;
}

QJsonObject handleInspectAccount(DriveClient& dc, const Destination& destination, Error& error) {
    const auto about = fetchAbout(dc, error);
    if (!about) return attachUpdatedSession(dc, {});
    const QJsonArray folders = listAccessibleFolders(dc, error);
    if (error) return attachUpdatedSession(dc, {});

    const QString folderId = destination.settings["folderId"].toString();
    bool folderValid = false;
    QString liveFolderName;
    if (!folderId.isEmpty()) {
        Error folderErr;
        folderValid = verifyFolder(dc, folderId, &liveFolderName, folderErr);
    }

    return attachUpdatedSession(dc, {
        {"accountId", about->accountId},
        {"accountName", about->accountName},
        {"accountEmail", about->accountEmail},
        {"folders", folders},
        {"folderId", folderId},
        {"folderValid", folderValid},
        {"folderName", liveFolderName}});
}

QJsonObject handleCreateFolder(DriveClient& dc, const QJsonObject& request, Error& error) {
    const QString name = request["name"].toString().trimmed();
    if (!validFileName(name)) {
        error = {QStringLiteral("gdrive_name_invalid"),
                 putgd::strings::storage::common::enter_a_valid_folder_name(), {}};
        return attachUpdatedSession(dc, {});
    }
    const QString parentId = request["parentId"].toString().trimmed();
    if (!parentId.isEmpty() && !validFolderId(parentId)) {
        error = {QStringLiteral("gdrive_settings_invalid"), putgd::strings::storage::gdrive_worker_main::invalid_parent_folder_id(), {}};
        return attachUpdatedSession(dc, {});
    }

    QJsonObject meta{{"name", name}, {"mimeType", folderMimeType}};
    if (!parentId.isEmpty()) meta["parents"] = QJsonArray{parentId};
    const QByteArray payload = QJsonDocument(meta).toJson(QJsonDocument::Compact);

    QUrl url(dc.apiBase() + QStringLiteral("/drive/v3/files"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("fields"), QStringLiteral("id,name,mimeType,trashed,parents"));
    url.setQuery(q);

    const Response r = dc.request("POST", url, {{"Content-Type", "application/json; charset=UTF-8"}}, &payload);
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("gdrive_create_folder_failed"),
                            putgd::strings::storage::gdrive_worker_main::couldnt_create_the_folder_in());
        return attachUpdatedSession(dc, {});
    }
    const QString id = r.json["id"].toString();
    const QString returnedName = r.json["name"].toString();
    if (id.isEmpty() || returnedName.isEmpty()) {
        error = {QStringLiteral("gdrive_protocol"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_returned_an_incomplete(), {}};
        return attachUpdatedSession(dc, {});
    }
    return attachUpdatedSession(dc, {{"folderId", id}, {"folderName", returnedName}, {"created", true}});
}

QJsonObject handleCheckName(DriveClient& dc, const Destination& destination, const QJsonObject& request, Error& error) {
    const QString candidate = request["candidate"].toString();
    if (!validFileName(candidate)) {
        error = {QStringLiteral("gdrive_name_invalid"), putgd::strings::storage::gdrive_worker_main::invalid_google_drive_file_name(), {}};
        return attachUpdatedSession(dc, {});
    }
    const QString folderId = destination.settings["folderId"].toString();
    if (!verifyFolder(dc, folderId, nullptr, error)) return attachUpdatedSession(dc, {});

    QJsonObject existing;
    if (!findExistingByName(dc, folderId, candidate, existing, error)) return attachUpdatedSession(dc, {});
    if (existing.isEmpty()) {
        // Return a stable proposed objectReference (matching GDriveProvider::serializationKey)
        // as required by OperationService preflight.
        return attachUpdatedSession(dc, {
            {"status", QStringLiteral("absent")},
            {"objectReference", QJsonObject{{"name", candidate},
                                            {"folderId", folderId},
                                            {"accountId", dc.session.accountId}}}});
    }
    const QString existingRev = existing["headRevisionId"].toString().trimmed();
    const QString existingToken = !existingRev.isEmpty() ? existingRev : parseVersionField(existing["version"]);
    return attachUpdatedSession(dc, {
        {"status", QStringLiteral("present")},
        {"objectReference", QJsonObject{{"fileId", existing["id"].toString()},
                                        {"name", existing["name"].toString()},
                                        {"folderId", folderId},
                                        {"accountId", dc.session.accountId}}},
        {"concurrencyToken", existingToken}});
}

QJsonObject uploadMultipart(DriveClient& dc, const Destination& destination, const QString& filePath,
                            const QString& candidate, const QString& contentType, const QString& folderId,
                            const QString& publicationId, const Hashes& hashes,
                            Error& error, bool& uncertain) {
    QJsonObject meta{
        {"name", candidate},
        {"parents", QJsonArray{folderId}},
        {"appProperties", QJsonObject{
            {publicationPropertyKey, publicationId},
            {sha256PropertyKey, QString::fromLatin1(hashes.sha256Hex)}}}};
    const QByteArray metaBytes = QJsonDocument(meta).toJson(QJsonDocument::Compact);
    const QByteArray boundary = "putgd-gdrive-" + QUuid::createUuid().toString(QUuid::Id128).toLatin1();
    QByteArray prefix;
    prefix.append("--" + boundary + "\r\n");
    prefix.append("Content-Type: application/json; charset=UTF-8\r\n\r\n");
    prefix.append(metaBytes);
    prefix.append("\r\n--" + boundary + "\r\n");
    prefix.append("Content-Type: " + (contentType.isEmpty() ? QByteArray("application/octet-stream") : contentType.toUtf8()) + "\r\n\r\n");
    const QByteArray suffix = "\r\n--" + boundary + "--\r\n";

    QUrl url(dc.apiBase() + QStringLiteral("/upload/drive/v3/files"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("uploadType"), QStringLiteral("multipart"));
    q.addQueryItem(QStringLiteral("fields"), fileMetaFields);
    url.setQuery(q);

    const auto runOnce = [&](bool& sentAny) -> Response {
        MultipartOneShot body(prefix, filePath, hashes.bytes, suffix);
        if (!body.open(QIODevice::ReadOnly)) {
            Response failed;
            failed.transport = true;
            failed.detail = putgd::strings::storage::common::couldnt_read_the_upload_file();
            return failed;
        }
        stdio.progress(QStringLiteral("uploading"), 0, hashes.bytes);
        const Response r = performHttp(
            dc.nam, "POST", url,
            {{"Authorization", QByteArray("Bearer ") + dc.session.accessToken.toUtf8()},
             {"Content-Type", "multipart/related; boundary=" + boundary}},
            &body, body.size(), dc.requestTimeoutMs,
            [&](qint64 sent, qint64) {
                const qint64 dataSent = qBound<qint64>(0, sent - prefix.size(), hashes.bytes);
                stdio.progress(dataSent >= hashes.bytes ? QStringLiteral("finalizing") : QStringLiteral("uploading"),
                               dataSent, hashes.bytes);
            });
        sentAny = body.consumed() > 0;
        return r;
    };

    bool sentAny = false;
    Response r = runOnce(sentAny);
    if (r.status == 401 && !isCancelled()) {
        dc.authExpired = true;
        uncertain = false;
        error = mapApiError(r, QStringLiteral("gdrive_auth_failed"),
                            putgd::strings::storage::gdrive_worker_main::google_drive_rejected_the_access());
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }

    if (r.aborted) {
        uncertain = sentAny;
        error = stoppedError();
        return attachUpdatedSession(dc, {{"status", sentAny ? QStringLiteral("unknown") : QStringLiteral("failed")}});
    }
    if (r.transport) {
        uncertain = sentAny;
        error = mapApiError(r, QStringLiteral("gdrive_transport_unknown"),
                            putgd::strings::storage::gdrive_worker_main::the_google_drive_upload_didnt());
        return attachUpdatedSession(dc, {{"status", sentAny ? QStringLiteral("unknown") : QStringLiteral("failed")}});
    }
    if (!r.ok()) {
        // HTTP 5xx after bytes were transmitted is ambiguous: Google Drive may have committed
        // the file before returning the error, so preserve unknown to force reconciliation.
        const bool serverAmbiguous = sentAny && r.status >= 500;
        uncertain = serverAmbiguous;
        error = mapApiError(r, QStringLiteral("gdrive_upload_failed"),
                            putgd::strings::storage::gdrive_worker_main::google_drive_refused_the_upload());
        return attachUpdatedSession(dc, {{"status", serverAmbiguous ? QStringLiteral("unknown") : QStringLiteral("failed")}});
    }

    const auto receipt = buildReceipt(destination, r.json, candidate, folderId, dc.session.accountId,
                                      publicationId, hashes.bytes, hashes.md5Hex, hashes.sha256Hex, error);
    if (!receipt) {
        uncertain = true;
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
    }
    stdio.progress(QStringLiteral("finalizing"), hashes.bytes, hashes.bytes);
    return attachUpdatedSession(dc, {{"status", QStringLiteral("uploaded")}, {"receipt", receipt->toJson()}});
}

QJsonObject uploadResumable(DriveClient& dc, const Destination& destination, const QString& filePath,
                            const QString& candidate, const QString& contentType, const QString& folderId,
                            const QString& publicationId, const Hashes& hashes, const QJsonObject& resume,
                            qint64 chunkBytes, Error& error, bool& uncertain) {
    // Align chunk size to Drive's required 256 KiB multiple.
    chunkBytes = qMax(chunkGranularityBytes, (chunkBytes / chunkGranularityBytes) * chunkGranularityBytes);
    const QString mime = contentType.isEmpty() ? QStringLiteral("application/octet-stream") : contentType;

    QString uploadUri = resume["uploadId"].toString();
    qint64 offset = 0;

    if (!uploadUri.isEmpty() && !validUploadUri(uploadUri, dc.settings)) uploadUri.clear();

    // Probe resumed session URI first if one was journaled from an earlier attempt.
    if (!uploadUri.isEmpty()) {
        const Response probe = dc.request(
            "PUT", QUrl(uploadUri, QUrl::StrictMode),
            {{"Content-Range", QByteArray("bytes */") + QByteArray::number(hashes.bytes)},
             {"Content-Length", "0"}},
            nullptr, qMax(15000, dc.connectTimeoutMs));
        if (probe.ok()) {
            const auto receipt = buildReceipt(destination, probe.json, candidate, folderId, dc.session.accountId,
                                              publicationId, hashes.bytes, hashes.md5Hex, hashes.sha256Hex, error);
            if (!receipt) { uncertain = true; return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}}); }
            return attachUpdatedSession(dc, {{"status", QStringLiteral("uploaded")}, {"receipt", receipt->toJson()}});
        }
        if (probe.status == 308) {
            const auto confirmed = parseRangeConfirmedBytes(probe.range, hashes.bytes);
            if (confirmed) {
                offset = *confirmed;
            } else {
                uncertain = true;
                error = {QStringLiteral("gdrive_protocol"),
                         putgd::strings::storage::gdrive_worker_main::google_drive_returned_an_invalid(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
            }
        } else if (probe.status == 404 || probe.status == 410) {
            // Session confirmed expired/gone: safe to start a fresh resumable upload.
            uploadUri.clear();
        } else {
            // Transient or auth error: preserve the existing session URI rather than creating a second one.
            uncertain = true;
            error = mapApiError(probe, QStringLiteral("gdrive_transport_unknown"),
                                putgd::strings::storage::gdrive_worker_main::couldnt_check_the_progress_of());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
        }
    }

    if (uploadUri.isEmpty()) {
        QJsonObject meta{
            {"name", candidate},
            {"parents", QJsonArray{folderId}},
            {"appProperties", QJsonObject{
                {publicationPropertyKey, publicationId},
                {sha256PropertyKey, QString::fromLatin1(hashes.sha256Hex)}}}};
        const QByteArray metaBytes = QJsonDocument(meta).toJson(QJsonDocument::Compact);

        QUrl initUrl(dc.apiBase() + QStringLiteral("/upload/drive/v3/files"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("uploadType"), QStringLiteral("resumable"));
        q.addQueryItem(QStringLiteral("fields"), fileMetaFields);
        initUrl.setQuery(q);

        const Response init = dc.request(
            "POST", initUrl,
            {{"Content-Type", "application/json; charset=UTF-8"},
             {"X-Upload-Content-Type", mime.toUtf8()},
             {"X-Upload-Content-Length", QByteArray::number(hashes.bytes)}},
            &metaBytes, qMax(20000, dc.connectTimeoutMs));
        if (!init.ok() || !validUploadUri(init.location, dc.settings)) {
            error = init.ok()
                        ? Error{QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::google_drive_returned_an_invalid_2(), {}}
                        : mapApiError(init, QStringLiteral("gdrive_upload_failed"), putgd::strings::storage::gdrive_worker_main::couldnt_start_the_resumable_google());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        }
        dc.mutationStarted = true;
        uploadUri = init.location;
        if (auto cpErr = checkpoint({{"uploadId", uploadUri}, {"publicationId", publicationId}})) {
            abortResumableSession(dc, uploadUri);
            error = cpErr;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        }
        offset = 0;
    }

    int noProgressAttempts = 0;
    bool finalChunkSent = false;
    dc.mutationStarted = true;

    while (offset < hashes.bytes) {
        if (isCancelled()) {
            const bool aborted = abortResumableSession(dc, uploadUri);
            uncertain = !aborted;
            error = stoppedError();
            return attachUpdatedSession(dc, {{"status", aborted ? QStringLiteral("failed") : QStringLiteral("unknown")}});
        }
        const qint64 remaining = hashes.bytes - offset;
        const qint64 len = remaining <= chunkBytes
                               ? remaining
                               : (chunkBytes / chunkGranularityBytes) * chunkGranularityBytes;
        const qint64 end = offset + len - 1;
        const bool isFinal = (offset + len) == hashes.bytes;

        OneShot chunkDev(filePath, offset, len);
        if (!chunkDev.open(QIODevice::ReadOnly)) {
            error = {QStringLiteral("artifact_invalid"), putgd::strings::storage::common::couldnt_read_the_upload_file(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        }
        const QByteArray contentRange = "bytes " + QByteArray::number(offset) + "-" + QByteArray::number(end) + "/" + QByteArray::number(hashes.bytes);
        stdio.progress(QStringLiteral("uploading"), offset, hashes.bytes);

        const Response r = performHttp(
            dc.nam, "PUT", QUrl(uploadUri, QUrl::StrictMode),
            {{"Authorization", QByteArray("Bearer ") + dc.session.accessToken.toUtf8()},
             {"Content-Type", mime.toUtf8()},
             {"Content-Range", contentRange}},
            &chunkDev, len, dc.requestTimeoutMs,
            [&](qint64 sent, qint64) {
                const qint64 current = qMin(hashes.bytes, offset + sent);
                stdio.progress(current >= hashes.bytes ? QStringLiteral("finalizing") : QStringLiteral("uploading"),
                               current, hashes.bytes);
            });

        if (isFinal && chunkDev.consumed() >= len) finalChunkSent = true;

        if (r.aborted) {
            if (finalChunkSent) {
                uncertain = true;
                error = stoppedError();
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
            }
            const bool aborted = abortResumableSession(dc, uploadUri);
            uncertain = !aborted;
            error = stoppedError();
            return attachUpdatedSession(dc, {{"status", aborted ? QStringLiteral("failed") : QStringLiteral("unknown")}});
        }

        if (r.ok()) {
            const auto receipt = buildReceipt(destination, r.json, candidate, folderId, dc.session.accountId,
                                              publicationId, hashes.bytes, hashes.md5Hex, hashes.sha256Hex, error);
            if (!receipt) {
                uncertain = true;
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
            }
            stdio.progress(QStringLiteral("finalizing"), hashes.bytes, hashes.bytes);
            return attachUpdatedSession(dc, {{"status", QStringLiteral("uploaded")}, {"receipt", receipt->toJson()}});
        }

        if (r.status == 308) {
            const auto confirmed = parseRangeConfirmedBytes(r.range, hashes.bytes);
            if (!confirmed) {
                uncertain = true;
                error = {QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::google_drive_returned_an_invalid_3(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
            }
            if (*confirmed <= offset) {
                if (++noProgressAttempts > 3) {
                    uncertain = true;
                    error = {QStringLiteral("gdrive_upload_stalled"),
                             putgd::strings::storage::gdrive_worker_main::google_drive_didnt_advance_the(), {}};
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
                }
            } else {
                noProgressAttempts = 0;
                offset = *confirmed;
            }
            continue;
        }

        // HTTP 401 during chunk transfer: preserve the checkpointed resumable session as unknown
        // rather than replaying upload initialization from scratch; an explicit retry will refresh
        // and resume from the confirmed byte offset.
        if (r.status == 401 && !isCancelled()) {
            dc.authExpired = true;
            uncertain = true;
            error = mapApiError(r, QStringLiteral("gdrive_auth_failed"),
                                putgd::strings::storage::gdrive_worker_main::google_drive_rejected_the_access_2());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
        }

        // Transient transport/5xx/429: probe committed offset before failing.
        if (r.transport || r.status == 429 || r.status >= 500) {
            if (++noProgressAttempts <= 3 && !isCancelled()) {
                const Response probe = dc.request(
                    "PUT", QUrl(uploadUri, QUrl::StrictMode),
                    {{"Content-Range", QByteArray("bytes */") + QByteArray::number(hashes.bytes)},
                     {"Content-Length", "0"}},
                    nullptr, qMax(15000, dc.connectTimeoutMs));
                if (probe.ok()) {
                    const auto receipt = buildReceipt(destination, probe.json, candidate, folderId, dc.session.accountId,
                                                      publicationId, hashes.bytes, hashes.md5Hex, hashes.sha256Hex, error);
                    if (!receipt) { uncertain = true; return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}}); }
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("uploaded")}, {"receipt", receipt->toJson()}});
                }
                if (probe.status == 308) {
                    const auto confirmed = parseRangeConfirmedBytes(probe.range, hashes.bytes);
                    if (confirmed && *confirmed >= offset) {
                        offset = *confirmed;
                        continue;
                    }
                }
            }
            uncertain = true;
            error = mapApiError(r, QStringLiteral("gdrive_transport_unknown"),
                                putgd::strings::storage::gdrive_worker_main::the_resumable_google_drive_upload());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
        }

        // 404/410 means upload session expired; clean failure.
        uncertain = finalChunkSent;
        error = mapApiError(r, QStringLiteral("gdrive_upload_failed"),
                            putgd::strings::storage::gdrive_worker_main::google_drive_refused_the_resumable());
        return attachUpdatedSession(dc, {{"status", finalChunkSent ? QStringLiteral("unknown") : QStringLiteral("failed")}});
    }

    uncertain = true;
    error = {QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::google_drive_didnt_confirm_the(), {}};
    return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
}

bool listFilePermissions(DriveClient& dc, const QString& fileId, QJsonArray& permissionsOut, Error& error);

QJsonObject handleUpload(DriveClient& dc, const Destination& destination, const QJsonObject& request,
                         Error& error, bool& uncertain) {
    const auto artifact = Artifact::fromJson(request["artifact"].toObject());
    const QString candidate = request["candidate"].toString();
    const QString publicationId = request["publicationId"].toString();
    const QString condition = request["condition"].toString();
    const QString folderId = destination.settings["folderId"].toString();

    if (condition != QLatin1String("absent")) {
        error = {QStringLiteral("unsupported_capability"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_uploads_dont_overwrite(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
    if (!validFileName(candidate) || publicationId.isEmpty()) {
        error = {QStringLiteral("gdrive_name_invalid"), putgd::strings::storage::common::invalid_upload_filename_publication_id(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
    if (!verifyFolder(dc, folderId, nullptr, error)) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }

    // Private upload protection: Google Drive children inherit parent folder permissions.
    // Refuse to upload a private file into a folder that has an anyone/domain sharing permission
    // or whose effective sharing permissions cannot be verified.
    const bool isPrivate = request.contains(QStringLiteral("privateUpload"))
                               ? request["privateUpload"].toBool()
                               : !destination.settings["shareByDefault"].toBool(true);
    if (isPrivate && folderId != rootFolderId) {
        QJsonArray folderPerms;
        Error permErr;
        if (!listFilePermissions(dc, folderId, folderPerms, permErr)) {
            error = permErr ? permErr
                            : Error{QStringLiteral("gdrive_folder_sharing_unknown"),
                                    putgd::strings::storage::gdrive_worker_main::couldnt_verify_that_the_selected(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        }
        for (const auto& v : folderPerms) {
            const QString ptype = v.toObject()["type"].toString();
            if (ptype == QLatin1String("anyone") || ptype == QLatin1String("domain")) {
                error = {QStringLiteral("gdrive_folder_shared"),
                         putgd::strings::storage::gdrive_worker_main::the_selected_google_drive_folder_3(),
                         {{"folderId", folderId}, {"permissionType", ptype}}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
            }
        }
    }

    stdio.progress(QStringLiteral("preparing"), 0, artifact.bytes);
    const auto hashes = hashFile(artifact.path);
    if (!hashes) {
        error = isCancelled()
                    ? stoppedError()
                    : Error{QStringLiteral("artifact_invalid"), putgd::strings::storage::common::couldnt_read_the_upload_file(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
    if (hashes->bytes != artifact.bytes || (!artifact.sha256.isEmpty() && QString::fromLatin1(hashes->sha256Hex) != artifact.sha256.toLower())) {
        error = {QStringLiteral("artifact_changed"), putgd::strings::storage::common::the_staged_file_changed_before(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }

    // Advisory pre-create collision check under drive.file scope.
    QJsonObject existing;
    if (!findExistingByName(dc, folderId, candidate, existing, error)) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
    if (!existing.isEmpty()) {
        error = {QStringLiteral("name_collision"),
                 putgd::strings::storage::gdrive_worker_main::a_file_with_that_name(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("collision")}});
    }

    const auto policyObj = request["policy"].toObject();
    const qint64 threshold = qMax<qint64>(1, qint64(policyObj["resumableThresholdBytes"].toDouble(5LL * 1024 * 1024)));
    const qint64 chunkBytes = qMax<qint64>(chunkGranularityBytes, qint64(policyObj["chunkBytes"].toDouble(8LL * 1024 * 1024)));

    if (hashes->bytes <= threshold) {
        return uploadMultipart(dc, destination, artifact.path, candidate, artifact.mime,
                               folderId, publicationId, *hashes, error, uncertain);
    }
    return uploadResumable(dc, destination, artifact.path, candidate, artifact.mime,
                           folderId, publicationId, *hashes, request["resume"].toObject(),
                           chunkBytes, error, uncertain);
}

QJsonObject handleStat(DriveClient& dc, const QJsonObject& request, Error& error) {
    const auto receipt = StorageReceipt::fromJson(request["receipt"].toObject());
    const QString fileId = receipt.objectReference["fileId"].toString();
    if (fileId.isEmpty()) {
        error = {QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::receipt_is_missing_google_drive(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}});
    }

    QUrl url(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("fields"), fileMetaFields);
    url.setQuery(q);

    const Response r = dc.request("GET", url, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
    if (r.status == 404) {
        // Under drive.file, Google Drive returns 404 both when a file is deleted and when the
        // file still exists but is no longer accessible to put.gd. Preserve unknown.
        error = {QStringLiteral("gdrive_not_found"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_returned_404_file(),
                 {{"httpStatus", 404}}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}});
    }
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("gdrive_stat_failed"),
                            putgd::strings::storage::gdrive_worker_main::couldnt_inspect_the_file_in());
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}});
    }
    if (r.json["trashed"].toBool()) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("missing")}, {"receipt", receipt.toJson()}});
    }
    const QString status = liveFileMatchesReceipt(r.json, receipt) ? QStringLiteral("own") : QStringLiteral("foreign");
    return attachUpdatedSession(dc, {{"status", status}, {"receipt", receipt.toJson()}});
}

QJsonObject handleReconcile(DriveClient& dc, const Destination& destination, const QJsonObject& request, Error& error) {
    const auto artifact = Artifact::fromJson(request["artifact"].toObject());
    const QString candidate = request["candidate"].toString();
    const QString publicationId = request["publicationId"].toString();
    const QString folderId = destination.settings["folderId"].toString();
    if (publicationId.isEmpty()) {
        error = {QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::missing_publication_id_reconciliation(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
    }

    const auto hashes = hashFile(artifact.path);
    if (!hashes) {
        error = isCancelled()
                    ? stoppedError()
                    : Error{QStringLiteral("artifact_invalid"), putgd::strings::storage::common::couldnt_read_the_staged_file(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
    }

    QJsonArray matchedFiles;
    QString pageToken;
    bool complete = false;
    for (int page = 0; page < maxListPages; ++page) {
        if (isCancelled()) {
            error = stoppedError();
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
        }
        QUrl url(dc.apiBase() + QStringLiteral("/drive/v3/files"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("q"),
                       putgd::strings::storage::gdrive_worker_main::appproperties_has_key_publication_property(publicationPropertyKey, escapeQueryString(publicationId)));
        q.addQueryItem(QStringLiteral("fields"), QStringLiteral("nextPageToken,files(%1)").arg(fileMetaFields));
        q.addQueryItem(QStringLiteral("pageSize"), QStringLiteral("100"));
        q.addQueryItem(QStringLiteral("spaces"), QStringLiteral("drive"));
        if (!pageToken.isEmpty()) q.addQueryItem(QStringLiteral("pageToken"), pageToken);
        url.setQuery(q);

        const Response r = dc.request("GET", url, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
        if (!r.ok()) {
            error = mapApiError(r, QStringLiteral("gdrive_reconcile_failed"),
                                putgd::strings::storage::gdrive_worker_main::couldnt_check_whether_the_upload());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
        }
        for (const auto& v : r.json["files"].toArray()) {
            matchedFiles.append(v);
            if (matchedFiles.size() > 1) {
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
            }
        }
        pageToken = r.json["nextPageToken"].toString();
        if (pageToken.isEmpty()) {
            complete = true;
            break;
        }
    }
    if (!complete) {
        error = {QStringLiteral("gdrive_reconcile_failed"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_returned_too_many_2(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
    }
    if (matchedFiles.isEmpty()) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("missing")}});
    }
    const auto fileObj = matchedFiles.first().toObject();
    const auto receipt = buildReceipt(destination, fileObj, candidate, folderId, dc.session.accountId,
                                      publicationId, hashes->bytes, hashes->md5Hex, hashes->sha256Hex, error);
    if (!receipt) {
        error = {};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("foreign")}});
    }
    return attachUpdatedSession(dc, {{"status", QStringLiteral("own")}, {"receipt", receipt->toJson()}});
}

bool listFilePermissions(DriveClient& dc, const QString& fileId, QJsonArray& permissionsOut, Error& error) {
    permissionsOut = {};
    QString pageToken;
    for (int page = 0; page < maxListPages; ++page) {
        if (isCancelled()) { error = stoppedError(); return false; }
        QUrl url(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId) + QStringLiteral("/permissions"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("fields"), QStringLiteral("nextPageToken,permissions(id,type,role)"));
        q.addQueryItem(QStringLiteral("pageSize"), QStringLiteral("100"));
        if (!pageToken.isEmpty()) q.addQueryItem(QStringLiteral("pageToken"), pageToken);
        url.setQuery(q);

        const Response r = dc.request("GET", url, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
        if (!r.ok()) {
            error = mapApiError(r, QStringLiteral("gdrive_share_failed"),
                                putgd::strings::storage::gdrive_worker_main::couldnt_read_google_drive_sharing());
            return false;
        }
        for (const auto& p : r.json["permissions"].toArray()) permissionsOut.append(p);
        pageToken = r.json["nextPageToken"].toString();
        if (pageToken.isEmpty()) return true;
    }
    error = {QStringLiteral("gdrive_share_failed"),
             putgd::strings::storage::gdrive_worker_main::google_drive_returned_too_many_3(), {}};
    return false;
}

bool hasAnyPublicPermission(const QJsonArray& perms) {
    for (const auto& v : perms) {
        if (v.toObject()["type"].toString() == QLatin1String("anyone")) return true;
    }
    return false;
}

QJsonObject handleShare(DriveClient& dc, const QJsonObject& request, Error& error, bool& uncertain) {
    auto receipt = StorageReceipt::fromJson(request["receipt"].toObject());
    const auto options = request["options"].toObject();
    const auto action = options["action"].toString();
    auto progress = request["progress"].toObject();
    const QString fileId = receipt.objectReference["fileId"].toString();
    if (fileId.isEmpty()) {
        error = {QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::receipt_is_missing_google_drive(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}});
    }

    // Verify live file still exists and belongs to this receipt before any sharing action.
    QUrl fileUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId));
    QUrlQuery fq;
    fq.addQueryItem(QStringLiteral("fields"), fileMetaFields);
    fileUrl.setQuery(fq);

    const Response live = dc.request("GET", fileUrl, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
    if (live.status == 404 || (live.ok() && live.json["trashed"].toBool())) {
        error = {QStringLiteral("gdrive_not_found"), putgd::strings::storage::gdrive_worker_main::the_uploaded_file_is_no(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }
    if (!live.ok()) {
        error = mapApiError(live, QStringLiteral("gdrive_share_failed"), putgd::strings::storage::gdrive_worker_main::couldnt_verify_the_file_in());
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }
    if (!liveFileMatchesReceipt(live.json, receipt)) {
        error = {QStringLiteral("gdrive_file_changed"), putgd::strings::storage::gdrive_worker_main::the_file_in_google_drive(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }
    const QString link = fileWebViewLink(live.json);

    const auto findPermission = [](const QJsonArray& perms, const QString& permId) -> std::optional<QJsonObject> {
        for (const auto& v : perms) {
            const auto o = v.toObject();
            if (!permId.isEmpty() && o["id"].toString() == permId) return o;
        }
        return std::nullopt;
    };

    const QString recordedPermId = progress["permissionId"].toString();

    if (action == QLatin1String("create")) {
        // Check if our recorded permission already exists (idempotent retry).
        if (!recordedPermId.isEmpty()) {
            QJsonArray perms;
            if (listFilePermissions(dc, fileId, perms, error)) {
                const auto found = findPermission(perms, recordedPermId);
                if (found && (*found)["type"].toString() == QLatin1String("anyone") &&
                    (*found)["role"].toString() == QLatin1String("reader")) {
                    receipt.directUrl = link;
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("shared")}, {"receipt", receipt.toJson()}, {"progress", progress}});
                }
            } else {
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
        }

        dc.mutationStarted = true;
        if (auto cpErr = checkpoint({{"phase", QStringLiteral("create_intent")}, {"fileId", fileId}})) {
            error = cpErr;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }

        QUrl permUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId) + QStringLiteral("/permissions"));
        QUrlQuery pq;
        pq.addQueryItem(QStringLiteral("fields"), QStringLiteral("id,type,role"));
        permUrl.setQuery(pq);
        const QByteArray payload = QJsonDocument(QJsonObject{{"role", QStringLiteral("reader")}, {"type", QStringLiteral("anyone")}}).toJson(QJsonDocument::Compact);

        const Response created = dc.request("POST", permUrl, {{"Content-Type", "application/json; charset=UTF-8"}}, &payload);
        if (created.transport || created.aborted) {
            uncertain = true;
            error = mapApiError(created, QStringLiteral("gdrive_share_failed"),
                                putgd::strings::storage::gdrive_worker_main::couldnt_confirm_whether_google_drive());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        if (!created.ok()) {
            error = mapApiError(created, QStringLiteral("gdrive_share_failed"),
                                putgd::strings::storage::gdrive_worker_main::google_drive_refused_to_create());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        const QString permId = created.json["id"].toString();
        const QString type = created.json["type"].toString();
        const QString role = created.json["role"].toString();
        if (permId.isEmpty() || type != QLatin1String("anyone") || role != QLatin1String("reader")) {
            // Unexpected permission returned: attempt to remove it so we don't leave unexpected access.
            if (!permId.isEmpty()) {
                CancelShield shield;
                dc.request("DELETE", QUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId) +
                                          QStringLiteral("/permissions/") + encodePathSegment(permId)),
                           {}, nullptr, 15000);
            }
            error = {QStringLiteral("gdrive_protocol"),
                     putgd::strings::storage::gdrive_worker_main::google_drive_returned_an_unexpected_2(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }

        progress = QJsonObject{{"permissionId", permId}};
        if (auto cpErr = checkpoint(progress)) {
            error = cpErr;
            uncertain = true;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }

        // Refresh webViewLink once after sharing so any resourceKey issued upon sharing is preserved.
        const Response afterShare = dc.request("GET", fileUrl, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
        receipt.directUrl = afterShare.ok() ? fileWebViewLink(afterShare.json) : link;
        return attachUpdatedSession(dc, {{"status", QStringLiteral("shared")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }

    if (action == QLatin1String("inspect")) {
        QJsonArray perms;
        if (!listFilePermissions(dc, fileId, perms, error)) {
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        if (!recordedPermId.isEmpty()) {
            const auto found = findPermission(perms, recordedPermId);
            if (found && (*found)["type"].toString() == QLatin1String("anyone") &&
                (*found)["role"].toString() == QLatin1String("reader")) {
                receipt.directUrl = link;
                return attachUpdatedSession(dc, {{"status", QStringLiteral("shared")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
            if (hasAnyPublicPermission(perms)) {
                error = {QStringLiteral("gdrive_share_ambiguous"),
                         putgd::strings::storage::gdrive_worker_main::another_sharing_permission_is_still(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")},
                                                 {"receipt", receipt.toJson()},
                                                 {"progress", QJsonObject{}},
                                                 {"forgetPermissionId", recordedPermId}});
            }
            receipt.directUrl.clear();
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")},
                                             {"receipt", receipt.toJson()},
                                             {"progress", QJsonObject{}},
                                             {"forgetPermissionId", recordedPermId}});
        }
        // No recorded permissionId (e.g. interrupted create_intent): check all public permissions.
        QStringList anyoneReaderIds;
        bool otherPublicPerm = false;
        for (const auto& v : perms) {
            const auto o = v.toObject();
            if (o["type"].toString() == QLatin1String("anyone")) {
                if (o["role"].toString() == QLatin1String("reader") && !o["id"].toString().isEmpty())
                    anyoneReaderIds.append(o["id"].toString());
                else
                    otherPublicPerm = true;
            }
        }
        if (anyoneReaderIds.isEmpty() && !otherPublicPerm) {
            receipt.directUrl.clear();
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")}, {"receipt", receipt.toJson()}, {"progress", QJsonObject{}}});
        }
        if (!otherPublicPerm && anyoneReaderIds.size() == 1 && progress["phase"].toString() == QLatin1String("create_intent")) {
            progress = QJsonObject{{"permissionId", anyoneReaderIds.first()}};
            receipt.directUrl = link;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("shared")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        error = {QStringLiteral("gdrive_share_ambiguous"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_reports_link_sharing(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }

    if (action == QLatin1String("revoke")) {
        if (recordedPermId.isEmpty()) {
            error = {QStringLiteral("gdrive_share_unknown"),
                     putgd::strings::storage::gdrive_worker_main::put_gd_has_no_recorded(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        QJsonArray perms;
        if (!listFilePermissions(dc, fileId, perms, error)) {
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        const auto found = findPermission(perms, recordedPermId);
        if (!found) {
            if (hasAnyPublicPermission(perms)) {
                error = {QStringLiteral("gdrive_share_ambiguous"),
                         putgd::strings::storage::gdrive_worker_main::put_gds_recorded_link_permission(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")},
                                                 {"receipt", receipt.toJson()},
                                                 {"progress", QJsonObject{}},
                                                 {"forgetPermissionId", recordedPermId}});
            }
            receipt.directUrl.clear();
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")},
                                             {"receipt", receipt.toJson()},
                                             {"progress", QJsonObject{}},
                                             {"forgetPermissionId", recordedPermId}});
        }
        if ((*found)["type"].toString() != QLatin1String("anyone") || (*found)["role"].toString() != QLatin1String("reader")) {
            error = {QStringLiteral("gdrive_share_changed"),
                     putgd::strings::storage::gdrive_worker_main::the_recorded_google_drive_permission(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        dc.mutationStarted = true;
        if (auto cpErr = checkpoint({{"phase", QStringLiteral("revoke_intent")}, {"permissionId", recordedPermId}})) {
            error = cpErr;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        const Response del = dc.request(
            "DELETE",
            QUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId) +
                 QStringLiteral("/permissions/") + encodePathSegment(recordedPermId)),
            {}, nullptr, qMax(15000, dc.connectTimeoutMs));
        if (del.ok() || del.status == 404) {
            // Re-list permissions completely to confirm the recorded permission is gone and
            // no other effective public permission remains. Retain recordedPermId until its
            // absence is confirmed so a later retry can still target it.
            QJsonArray afterPerms;
            Error listErr;
            if (!listFilePermissions(dc, fileId, afterPerms, listErr)) {
                error = listErr ? listErr
                                : Error{QStringLiteral("gdrive_share_revoke_failed"),
                                        putgd::strings::storage::gdrive_worker_main::couldnt_verify_that_the_google(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")},
                                                 {"receipt", receipt.toJson()},
                                                 {"progress", progress}});
            }
            if (findPermission(afterPerms, recordedPermId).has_value()) {
                error = {QStringLiteral("gdrive_share_revoke_failed"),
                         putgd::strings::storage::gdrive_worker_main::google_drive_still_reports_the(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")},
                                                 {"receipt", receipt.toJson()},
                                                 {"progress", progress}});
            }
            if (hasAnyPublicPermission(afterPerms)) {
                error = {QStringLiteral("gdrive_share_ambiguous"),
                         putgd::strings::storage::gdrive_worker_main::removed_put_gds_share_link(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")},
                                                 {"receipt", receipt.toJson()},
                                                 {"progress", QJsonObject{}},
                                                 {"forgetPermissionId", recordedPermId}});
            }
            receipt.directUrl.clear();
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")},
                                             {"receipt", receipt.toJson()},
                                             {"progress", QJsonObject{}},
                                             {"forgetPermissionId", recordedPermId}});
        }
        uncertain = del.transport || del.aborted;
        error = mapApiError(del, QStringLiteral("gdrive_share_revoke_failed"),
                            putgd::strings::storage::gdrive_worker_main::couldnt_revoke_the_google_drive());
        return attachUpdatedSession(dc, {{"status", uncertain ? QStringLiteral("unknown") : QStringLiteral("failed")},
                                         {"receipt", receipt.toJson()}, {"progress", progress}});
    }

    error = {QStringLiteral("invalid_request"), putgd::strings::storage::gdrive_worker_main::unknown_google_drive_share_action(), {}};
    return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}});
}

QJsonObject handleRemove(DriveClient& dc, const QJsonObject& request, Error& error, bool& uncertain) {
    const auto receipt = StorageReceipt::fromJson(request["receipt"].toObject());
    auto progress = request["progress"].toObject();
    const QString fileId = receipt.objectReference["fileId"].toString();
    if (fileId.isEmpty() || receipt.concurrencyToken.isEmpty() || receipt.publicationId.isEmpty()) {
        error = {QStringLiteral("unsupported_capability"),
                 putgd::strings::storage::gdrive::upload_receipt_is_missing_the(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"progress", progress}});
    }

    const bool hadDeleteIntent = progress["phase"].toString() == QLatin1String("delete_intent");
    if (!hadDeleteIntent) {
        dc.mutationStarted = true;
        progress = QJsonObject{{"schemaVersion", 1}, {"phase", QStringLiteral("delete_intent")}, {"fileId", fileId}};
        if (auto cpErr = checkpoint(progress)) {
            error = cpErr;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"progress", request["progress"].toObject()}});
        }
    }

    QUrl fileUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId));
    QUrlQuery fq;
    fq.addQueryItem(QStringLiteral("fields"), fileMetaFields);
    fileUrl.setQuery(fq);

    const Response live = dc.request("GET", fileUrl, {}, nullptr, qMax(15000, dc.connectTimeoutMs));
    if (live.status == 404) {
        // Under drive.file, 404 cannot distinguish deletion from lost access to an existing file.
        uncertain = true;
        error = {QStringLiteral("gdrive_not_found"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_returned_404_file(),
                 {{"httpStatus", 404}}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"progress", progress}});
    }
    if (live.ok() && live.json["trashed"].toBool()) {
        return attachUpdatedSession(dc, {{"status", hadDeleteIntent ? QStringLiteral("removed") : QStringLiteral("already_missing")},
                                         {"progress", progress}});
    }
    if (!live.ok()) {
        uncertain = live.transport || live.aborted;
        error = mapApiError(live, QStringLiteral("gdrive_delete_failed"),
                            putgd::strings::storage::gdrive_worker_main::couldnt_verify_the_file_in_2());
        return attachUpdatedSession(dc, {{"status", uncertain ? QStringLiteral("unknown") : QStringLiteral("failed")},
                                         {"progress", progress}});
    }
    if (!liveFileMatchesReceipt(live.json, receipt)) {
        error = {QStringLiteral("remote_changed"),
                 putgd::strings::storage::gdrive_worker_main::the_file_in_google_drive_2(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("changed")}, {"progress", progress}});
    }

    dc.mutationStarted = true;
    const Response del = dc.request("DELETE", QUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId)),
                                    {}, nullptr, qMax(15000, dc.connectTimeoutMs));
    if (del.ok()) return attachUpdatedSession(dc, {{"status", QStringLiteral("removed")}, {"progress", progress}});
    if (del.status == 404) {
        uncertain = true;
        error = {QStringLiteral("gdrive_not_found"),
                 putgd::strings::storage::gdrive_worker_main::google_drive_returned_404_deleting(),
                 {{"httpStatus", 404}}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"progress", progress}});
    }
    uncertain = del.transport || del.aborted;
    error = mapApiError(del, QStringLiteral("gdrive_delete_failed"),
                        putgd::strings::storage::gdrive_worker_main::google_drive_refused_to_the());
    return attachUpdatedSession(dc, {{"status", uncertain ? QStringLiteral("unknown") : QStringLiteral("failed")},
                                     {"progress", progress}});
}

QJsonObject handleAbandon(DriveClient& dc, const QJsonObject& request, Error& error) {
    const QString uploadUri = request["journal"].toObject()["uploadId"].toString();
    if (uploadUri.isEmpty()) return attachUpdatedSession(dc, {{"abandoned", true}});
    if (!validUploadUri(uploadUri, dc.settings)) {
        error = {QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::refused_to_cancel_an_unrecognized(), {}};
        return attachUpdatedSession(dc, {{"abandoned", false}});
    }
    const bool ok = abortResumableSession(dc, uploadUri);
    if (!ok) {
        error = {QStringLiteral("gdrive_abandon_failed"),
                 putgd::strings::storage::gdrive_worker_main::couldnt_cancel_the_unfinished_resumable(), {}};
    }
    return attachUpdatedSession(dc, {{"abandoned", ok}});
}

QJsonObject handleTestDestination(DriveClient& dc, const Destination& destination, Error& error) {
    const auto about = fetchAbout(dc, error);
    if (!about) return attachUpdatedSession(dc, {});

    const QString folderId = destination.settings["folderId"].toString();
    QString liveFolderName;
    if (!verifyFolder(dc, folderId, &liveFolderName, error)) return attachUpdatedSession(dc, {});

    const bool shareEnabled = destination.settings["shareByDefault"].toBool(true);
    if (!shareEnabled && folderId != rootFolderId) {
        QJsonArray folderPerms;
        Error permErr;
        if (!listFilePermissions(dc, folderId, folderPerms, permErr)) {
            error = permErr ? permErr
                            : Error{QStringLiteral("gdrive_folder_sharing_unknown"),
                                    putgd::strings::storage::gdrive_worker_main::couldnt_verify_that_the_selected_2(), {}};
            return attachUpdatedSession(dc, {});
        }
        for (const auto& v : folderPerms) {
            const QString ptype = v.toObject()["type"].toString();
            if (ptype == QLatin1String("anyone") || ptype == QLatin1String("domain")) {
                error = {QStringLiteral("gdrive_folder_shared"),
                         putgd::strings::storage::gdrive_worker_main::the_selected_google_drive_folder_3(),
                         {{"folderId", folderId}, {"permissionType", ptype}}};
                return attachUpdatedSession(dc, {});
            }
        }
    }
    const QString uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString candidate = QStringLiteral("putgd-test-") + uuid + QStringLiteral(".txt");
    const QString pubId = QStringLiteral("test-") + uuid;
    const QByteArray testBytes = ("put.gd Google Drive destination test " + uuid + "\n").toUtf8();
    const QByteArray md5Hex = QCryptographicHash::hash(testBytes, QCryptographicHash::Md5).toHex().toLower();
    const QByteArray sha256Hex = QCryptographicHash::hash(testBytes, QCryptographicHash::Sha256).toHex().toLower();

    dc.mutationStarted = true;
    if (auto cpErr = checkpoint({{"schemaVersion", 1},
                                 {"phase", QStringLiteral("synthetic_upload_intent")},
                                 {"destination", destination.toJson()},
                                 {"candidate", candidate},
                                 {"publicationId", pubId}})) {
        error = cpErr;
        return attachUpdatedSession(dc, {});
    }

    // Upload synthetic test file via multipart.
    QJsonObject meta{
        {"name", candidate},
        {"parents", QJsonArray{folderId}},
        {"appProperties", QJsonObject{
            {publicationPropertyKey, pubId},
            {sha256PropertyKey, QString::fromLatin1(sha256Hex)}}}};
    const QByteArray metaBytes = QJsonDocument(meta).toJson(QJsonDocument::Compact);
    const QByteArray boundary = "putgd-gdrive-test-" + QUuid::createUuid().toString(QUuid::Id128).toLatin1();
    QByteArray body;
    body.append("--" + boundary + "\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n");
    body.append(metaBytes);
    body.append("\r\n--" + boundary + "\r\nContent-Type: text/plain\r\n\r\n");
    body.append(testBytes);
    body.append("\r\n--" + boundary + "--\r\n");

    QUrl uploadUrl(dc.apiBase() + QStringLiteral("/upload/drive/v3/files"));
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("uploadType"), QStringLiteral("multipart"));
    uq.addQueryItem(QStringLiteral("fields"), fileMetaFields);
    uploadUrl.setQuery(uq);

    const Response up = dc.request("POST", uploadUrl,
                                   {{"Content-Type", "multipart/related; boundary=" + boundary}}, &body);
    if (!up.ok()) {
        error = mapApiError(up, QStringLiteral("gdrive_upload_failed"),
                            putgd::strings::storage::gdrive_worker_main::couldnt_upload_the_test_file());
        return attachUpdatedSession(dc, {{"publicReachable", false}, {"cleanupStatus", QStringLiteral("unknown")}});
    }
    const auto receipt = buildReceipt(destination, up.json, candidate, folderId, about->accountId,
                                      pubId, testBytes.size(), md5Hex, sha256Hex, error);
    if (!receipt) {
        return attachUpdatedSession(dc, {{"publicReachable", false}, {"cleanupStatus", QStringLiteral("unknown")}});
    }
    if (auto cpErr = checkpoint({{"schemaVersion", 1}, {"phase", QStringLiteral("synthetic_uploaded")}, {"receipt", receipt->toJson()}})) {
        error = cpErr;
        return attachUpdatedSession(dc, {{"publicReachable", false}, {"cleanupStatus", QStringLiteral("unconfirmed")}});
    }

    const QString fileId = receipt->objectReference["fileId"].toString();
    bool publicReachable = !shareEnabled;
    bool shareVerified = false;
    QString createdPermId;
    Error shareErr;

    if (shareEnabled) {
        QUrl permUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId) + QStringLiteral("/permissions"));
        QUrlQuery pq;
        pq.addQueryItem(QStringLiteral("fields"), QStringLiteral("id,type,role"));
        permUrl.setQuery(pq);
        const QByteArray permPayload = QJsonDocument(QJsonObject{{"role", QStringLiteral("reader")}, {"type", QStringLiteral("anyone")}}).toJson(QJsonDocument::Compact);
        const Response permResp = dc.request("POST", permUrl, {{"Content-Type", "application/json; charset=UTF-8"}}, &permPayload);
        if (!permResp.ok() || permResp.json["id"].toString().isEmpty() ||
            permResp.json["type"].toString() != QLatin1String("anyone") ||
            permResp.json["role"].toString() != QLatin1String("reader")) {
            shareErr = permResp.ok()
                           ? Error{QStringLiteral("gdrive_share_failed"), putgd::strings::storage::gdrive_worker_main::google_drive_returned_an_unexpected_2(), {}}
                           : mapApiError(permResp, QStringLiteral("gdrive_share_failed"),
                                         putgd::strings::storage::gdrive_worker_main::google_drive_refused_to_create_2());
        } else {
            createdPermId = permResp.json["id"].toString();
            QJsonArray perms;
            if (listFilePermissions(dc, fileId, perms, shareErr)) {
                for (const auto& v : perms) {
                    const auto o = v.toObject();
                    if (o["id"].toString() == createdPermId &&
                        o["type"].toString() == QLatin1String("anyone") &&
                        o["role"].toString() == QLatin1String("reader")) {
                        shareVerified = true;
                        break;
                    }
                }
            }
            if (shareVerified) {
                // Verify the public link anonymously with a fresh unauthenticated manager when pointing to loopback or Drive.
                const QString link = receipt->objectReference["webViewLink"].toString();
                if (!link.isEmpty()) {
                    QNetworkAccessManager anon;
                    const Response getLink = performHttp(anon, "GET", QUrl(link, QUrl::StrictMode), {}, nullptr, -1, 15000, {}, true);
                    const bool redirectedToLogin = getLink.finalUrl.host().compare(QLatin1String("accounts.google.com"), Qt::CaseInsensitive) == 0;
                    if (getLink.ok() && !redirectedToLogin) {
                        publicReachable = true;
                    } else {
                        shareErr = {QStringLiteral("gdrive_link_unreachable"),
                                    putgd::strings::storage::gdrive_worker_main::the_google_drive_share_link(),
                                    {{"httpStatus", getLink.status}}};
                    }
                } else {
                    publicReachable = true;
                }
            } else if (!shareErr) {
                shareErr = {QStringLiteral("gdrive_share_failed"),
                            putgd::strings::storage::gdrive_worker_main::couldnt_verify_the_share_permission(), {}};
            }
            // Durably checkpoint intent before revoking the test permission.
            CancelShield shield;
            if (auto cpErr = checkpoint({{"schemaVersion", 1},
                                         {"phase", QStringLiteral("synthetic_share_revoke_intent")},
                                         {"fileId", fileId},
                                         {"permissionId", createdPermId}})) {
                if (!shareErr) shareErr = cpErr;
            } else {
                dc.request("DELETE", QUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId) +
                                          QStringLiteral("/permissions/") + encodePathSegment(createdPermId)),
                           {}, nullptr, 15000);
            }
        }
    }

    // Conditionally delete the synthetic test file (even if sharing check failed),
    // requiring durable checkpoint acknowledgement before DELETE and after confirmation.
    QString cleanupStatus = QStringLiteral("unconfirmed");
    Error cleanupErr;
    {
        CancelShield shield;
        if (auto cpErr = checkpoint({{"schemaVersion", 1},
                                     {"phase", QStringLiteral("synthetic_cleanup_intent")},
                                     {"target", receipt->toJson()}})) {
            cleanupErr = cpErr;
        } else {
            QUrl fileUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId));
            QUrlQuery fq;
            fq.addQueryItem(QStringLiteral("fields"), fileMetaFields);
            fileUrl.setQuery(fq);
            const Response live = dc.request("GET", fileUrl, {}, nullptr, 15000);
            if (live.ok() && live.json["trashed"].toBool()) {
                cleanupStatus = QStringLiteral("missing");
            } else if (live.ok() && liveFileMatchesReceipt(live.json, *receipt)) {
                const Response del = dc.request("DELETE", QUrl(dc.apiBase() + QStringLiteral("/drive/v3/files/") + encodePathSegment(fileId)),
                                                {}, nullptr, 15000);
                if (del.ok()) cleanupStatus = QStringLiteral("removed");
                else if (del.status == 404) {
                    cleanupErr = {QStringLiteral("gdrive_cleanup_unconfirmed"),
                                  putgd::strings::storage::gdrive_worker_main::google_drive_returned_404_deleting_2(),
                                  {{"httpStatus", 404}}};
                } else {
                    cleanupErr = mapApiError(del, QStringLiteral("gdrive_cleanup_failed"),
                                             putgd::strings::storage::gdrive_worker_main::couldnt_the_synthetic_test_file());
                }
            } else {
                cleanupErr = {QStringLiteral("gdrive_cleanup_unconfirmed"),
                              putgd::strings::storage::gdrive_worker_main::couldnt_confirm_the_synthetic_test(), {}};
            }
            // Emit terminal cleanup checkpoint compatible with DestinationTestTrail::completed()
            // (phase "done" with target); only report removed/missing once durably acknowledged.
            if (cleanupStatus == QLatin1String("removed") || cleanupStatus == QLatin1String("missing")) {
                if (auto doneErr = checkpoint({{"schemaVersion", 1},
                                               {"phase", QStringLiteral("done")},
                                               {"target", receipt->toJson()},
                                               {"cleanupStatus", cleanupStatus}})) {
                    cleanupStatus = QStringLiteral("unconfirmed");
                    cleanupErr = doneErr;
                }
            } else {
                checkpoint({{"schemaVersion", 1},
                            {"phase", QStringLiteral("synthetic_cleanup_unconfirmed")},
                            {"target", receipt->toJson()},
                            {"cleanupStatus", cleanupStatus}});
            }
        }
    }

    // Resumable initiate + cancel probe (proves large-file upload support).
    QJsonObject resumableResult{{"start", QStringLiteral("skipped")}};
    Error resumableErr;
    if (!shareErr && !cleanupErr && isCancelled()) {
        resumableErr = stoppedError();
    } else if (!shareErr && !cleanupErr && !isCancelled()) {
        if (auto cpErr = checkpoint({{"schemaVersion", 1},
                                     {"phase", QStringLiteral("synthetic_resumable_intent")},
                                     {"destination", destination.toJson()}})) {
            resumableErr = cpErr;
        } else {
            QJsonObject rMeta{
                {"name", QStringLiteral("putgd-resumable-test-") + uuid + QStringLiteral(".bin")},
                {"parents", QJsonArray{folderId}},
                {"appProperties", QJsonObject{{publicationPropertyKey, QStringLiteral("resumable-") + uuid}}}};
            const QByteArray rMetaBytes = QJsonDocument(rMeta).toJson(QJsonDocument::Compact);
            QUrl initUrl(dc.apiBase() + QStringLiteral("/upload/drive/v3/files"));
            QUrlQuery iq;
            iq.addQueryItem(QStringLiteral("uploadType"), QStringLiteral("resumable"));
            initUrl.setQuery(iq);
            const Response init = dc.request(
                "POST", initUrl,
                {{"Content-Type", "application/json; charset=UTF-8"},
                 {"X-Upload-Content-Type", "application/octet-stream"},
                 {"X-Upload-Content-Length", "1048576"}},
                &rMetaBytes, 15000);
            if (init.ok() && validUploadUri(init.location, dc.settings)) {
                if (auto startErr = checkpoint({{"schemaVersion", 1},
                                                {"phase", QStringLiteral("synthetic_resumable_started")},
                                                {"uploadId", init.location}})) {
                    resumableResult = {{"start", QStringLiteral("ok")}, {"cancel", QStringLiteral("unconfirmed")}};
                    resumableErr = startErr;
                } else {
                    const bool canceled = abortResumableSession(dc, init.location);
                    const QString cancelState = canceled ? QStringLiteral("ok") : QStringLiteral("unconfirmed");
                    if (auto finErr = checkpoint({{"schemaVersion", 1},
                                                  {"phase", QStringLiteral("synthetic_resumable_finished")},
                                                  {"uploadId", init.location},
                                                  {"cancel", cancelState}})) {
                        resumableResult = {{"start", QStringLiteral("ok")}, {"cancel", QStringLiteral("unconfirmed")}};
                        resumableErr = finErr;
                    } else {
                        resumableResult = {{"start", QStringLiteral("ok")}, {"cancel", cancelState}};
                        if (!canceled) {
                            resumableErr = {QStringLiteral("gdrive_resumable_cancel_failed"),
                                            putgd::strings::storage::gdrive_worker_main::started_a_resumable_upload_test(), {}};
                        }
                    }
                }
            } else {
                resumableErr = init.ok()
                                   ? Error{QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::google_drive_returned_an_invalid_4(), {}}
                                   : mapApiError(init, QStringLiteral("gdrive_resumable_failed"),
                                                 putgd::strings::storage::gdrive_worker_main::couldnt_start_a_resumable_upload());
                resumableResult = {{"start", QStringLiteral("failed")}};
            }
        }
    }

    if (shareErr) error = shareErr;
    else if (cleanupErr) error = cleanupErr;
    else if (resumableErr) error = resumableErr;

    return attachUpdatedSession(dc, {
        {"accountId", about->accountId},
        {"accountName", about->accountName},
        {"folderId", folderId},
        {"folderName", liveFolderName},
        {"shareTested", shareEnabled},
        {"shareVerified", shareVerified},
        {"publicReachable", publicReachable},
        {"cleanupStatus", cleanupStatus},
        {"resumable", resumableResult}});
}

QJsonObject dispatch(QNetworkAccessManager& nam, QJsonObject& request, Error& error, bool& uncertain) {
    cancelShielded = false;
    const QString method = request["method"].toString();
    if (method == QLatin1String("signIn")) return handleSignIn(request, error, uncertain);
    if (method == QLatin1String("refreshToken")) return handleRefreshToken(request, error);
    if (method == QLatin1String("signOut")) return handleSignOut(request, error);

    DriveClient dc(nam);
    Destination destination;
    if (!initDriveClient(request, dc, destination, error)) return {};
    struct Wipe { DriveClient& d; ~Wipe() { cleanseClient(d.client); cleanseSession(d.session); } } wipe{dc};

    if (method == QLatin1String("inspectAccount")) return handleInspectAccount(dc, destination, error);
    if (method == QLatin1String("createFolder")) return handleCreateFolder(dc, request, error);
    if (method == QLatin1String("checkName")) return handleCheckName(dc, destination, request, error);
    if (method == QLatin1String("upload")) return handleUpload(dc, destination, request, error, uncertain);
    if (method == QLatin1String("stat")) return handleStat(dc, request, error);
    if (method == QLatin1String("reconcile")) return handleReconcile(dc, destination, request, error);
    if (method == QLatin1String("share")) return handleShare(dc, request, error, uncertain);
    if (method == QLatin1String("remove")) return handleRemove(dc, request, error, uncertain);
    if (method == QLatin1String("abandon")) return handleAbandon(dc, request, error);
    if (method == QLatin1String("testDestination")) return handleTestDestination(dc, destination, error);

    error = {QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_worker_main::unknown_google_drive_helper_method(), {}};
    return {};
}
}
}

int main(int argc, char** argv) {
    return putgd::gdrive::stdio.runSession(argc, argv, "putgd-gdrive-worker", putgd::buildManifestJson(),
                                           putgd::useHostCaBundle, [](const putgd::worker::Stdio::Serve& serve) {
                                               QNetworkAccessManager nam;
                                               nam.setCookieJar(new putgd::gdrive::NoCookies);
                                               serve([&](QJsonObject& request, putgd::Error& error, bool& uncertain) {
                                                   return putgd::gdrive::dispatch(nam, request, error, uncertain);
                                               });
                                           });
}
