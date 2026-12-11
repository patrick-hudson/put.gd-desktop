// putgd-dropbox-worker: one Dropbox API v2 / OAuth2 PKCE request per process (#2359).
//
// The resident writes one request line on stdin: {schemaVersion:1, method, destination,
// credentials:{appKey?, oauthSessionJson?}, policy:{...}, ...}. Secrets arrive only on
// stdin, never in argv or the environment, and are scrubbed before exit.
#include "DropboxBuiltInOAuth.h"
#include "DropboxCommon.h"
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
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include "putgd/strings/storage.h"

#ifndef PUTGD_DROPBOX_APP_KEY
#define PUTGD_DROPBOX_APP_KEY ""
#endif

namespace putgd::dropbox {
namespace {
constexpr qint64 maximumLine = 256 * 1024;
constexpr qint64 maximumResponseBytes = 8 * 1024 * 1024;
constexpr int maxLoopbackRequests = 32;
constexpr int maxLoopbackHeaderBytes = 16 * 1024;
constexpr int signInTimeoutMs = 20 * 60 * 1000;
constexpr int maxListPages = 20;
constexpr int maxFoldersReturned = 500;

worker::Stdio stdio{maximumLine, QStringLiteral("dropbox")};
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

void cleanseSession(OAuthSession& s) {
    cleanse(s.refreshToken);
    cleanse(s.accessToken);
    cleanse(s.appKey);
}

Error checkpoint(const QJsonObject& journal) { return stdio.checkpoint(journal); }

Error stoppedError() {
    return {QStringLiteral("cancelled"),
            putgd::strings::storage::dropbox_worker_main::cancelled_requests_already_sent_to(), {}};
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
        if (fromFile_ && length_ > 0 && (!file_.open(QIODevice::ReadOnly) || !file_.seek(offset_))) return false;
        return QIODevice::open(mode);
    }
    void close() override { if (fromFile_ && file_.isOpen()) file_.close(); QIODevice::close(); }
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

struct Response {
    int status = 0;
    QByteArray body;
    QJsonObject json;
    QUrl finalUrl;
    bool transport = false;
    bool aborted = false;
    QString detail;
    bool ok() const { return status >= 200 && status < 300; }
    QString errorSummary() const { return json["error_summary"].toString(); }
    QString errorTag() const {
        if (json["error"].isObject()) return json["error"].toObject()[".tag"].toString();
        return json["error"].toString();
    }
    QString nestedTag(const QString& field) const {
        return json["error"].toObject()[field].toObject()[".tag"].toString();
    }
};

struct Hashes {
    QByteArray contentHashHex;
    QByteArray sha256Hex;
    qint64 bytes = 0;
};

std::optional<Hashes> hashFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
    QCryptographicHash wholeSha(QCryptographicHash::Sha256);
    QCryptographicHash overallContent(QCryptographicHash::Sha256);
    QCryptographicHash blockHash(QCryptographicHash::Sha256);
    qint64 blockBytes = 0;
    Hashes out;
    QByteArray buf(64 * 1024, Qt::Uninitialized);
    for (;;) {
        const qint64 n = file.read(buf.data(), buf.size());
        if (n < 0) return std::nullopt;
        if (n == 0) break;
        wholeSha.addData(QByteArrayView(buf.constData(), n));
        qint64 pos = 0;
        while (pos < n) {
            const qint64 take = qMin(n - pos, contentHashBlockBytes - blockBytes);
            blockHash.addData(QByteArrayView(buf.constData() + pos, take));
            blockBytes += take;
            pos += take;
            if (blockBytes == contentHashBlockBytes) {
                overallContent.addData(blockHash.result());
                blockHash.reset();
                blockBytes = 0;
            }
        }
        out.bytes += n;
        if (isCancelled()) return std::nullopt;
    }
    if (blockBytes > 0) overallContent.addData(blockHash.result());
    out.contentHashHex = overallContent.result().toHex().toLower();
    out.sha256Hex = wholeSha.result().toHex().toLower();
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

bool isPathNotFound(const Response& r) {
    if (r.status != 409) return false;
    const QString tag = r.errorTag();
    const QString summary = r.errorSummary();
    return (tag == QLatin1String("path") && r.nestedTag(QStringLiteral("path")) == QLatin1String("not_found")) ||
           (tag == QLatin1String("path_lookup") && r.nestedTag(QStringLiteral("path_lookup")) == QLatin1String("not_found")) ||
           summary.startsWith(QLatin1String("path/not_found")) ||
           summary.startsWith(QLatin1String("path_lookup/not_found"));
}

bool isPathConflict(const Response& r) {
    if (r.status != 409) return false;
    const QString tag = r.errorTag();
    const QString summary = r.errorSummary();
    return (tag == QLatin1String("path") && r.nestedTag(QStringLiteral("path")) == QLatin1String("conflict")) ||
           (tag == QLatin1String("path_write") && r.nestedTag(QStringLiteral("path_write")) == QLatin1String("conflict")) ||
           summary.startsWith(QLatin1String("path/conflict")) ||
           summary.startsWith(QLatin1String("path_write/conflict"));
}

bool isInsufficientSpace(const Response& r) {
    if (r.status != 409) return false;
    const QString summary = r.errorSummary();
    return summary.contains(QLatin1String("insufficient_space")) ||
           (r.errorTag() == QLatin1String("path") && r.nestedTag(QStringLiteral("path")) == QLatin1String("insufficient_space"));
}

bool isSharedLinkAlreadyExists(const Response& r) {
    return r.status == 409 &&
           (r.errorTag() == QLatin1String("shared_link_already_exists") ||
            r.errorSummary().startsWith(QLatin1String("shared_link_already_exists")));
}

bool isSharedLinkNotFound(const Response& r) {
    return r.status == 409 &&
           (r.errorTag() == QLatin1String("shared_link_not_found") ||
            r.errorSummary().startsWith(QLatin1String("shared_link_not_found")));
}

std::optional<qint64> extractIncorrectOffset(const Response& r) {
    if (r.status != 409) return std::nullopt;
    const auto errObj = r.json["error"].toObject();
    if (errObj[".tag"].toString() == QLatin1String("incorrect_offset")) {
        return parseInt64Field(errObj["correct_offset"]);
    }
    if (errObj[".tag"].toString() == QLatin1String("lookup_failed")) {
        const auto lf = errObj["lookup_failed"].toObject();
        if (lf[".tag"].toString() == QLatin1String("incorrect_offset")) {
            return parseInt64Field(lf["correct_offset"]);
        }
    }
    return std::nullopt;
}

bool isSessionNotFoundOrClosed(const Response& r) {
    if (r.status != 409) return false;
    const auto errObj = r.json["error"].toObject();
    const QString tag = errObj[".tag"].toString();
    if (tag == QLatin1String("not_found") || tag == QLatin1String("closed")) return true;
    if (tag == QLatin1String("lookup_failed")) {
        const QString sub = errObj["lookup_failed"].toObject()[".tag"].toString();
        return sub == QLatin1String("not_found") || sub == QLatin1String("closed");
    }
    const QString summary = r.errorSummary();
    return summary.startsWith(QLatin1String("not_found")) ||
           summary.startsWith(QLatin1String("closed")) ||
           summary.startsWith(QLatin1String("lookup_failed/not_found")) ||
           summary.startsWith(QLatin1String("lookup_failed/closed"));
}

std::optional<QString> resolveAppKey(const QString& overrideAppKey, Error& error) {
    const QString trimmed = overrideAppKey.trimmed();
    if (!trimmed.isEmpty()) {
        if (!validAppKey(trimmed)) {
            error = {QStringLiteral("credential_invalid"),
                     putgd::strings::storage::dropbox::enter_a_valid_dropbox_app(), {}};
            return std::nullopt;
        }
        return trimmed;
    }
    QString builtIn = QString::fromUtf8(PUTGD_DROPBOX_APP_KEY).trimmed();
    if (!builtIn.isEmpty() && validAppKey(builtIn)) return builtIn;
    cleanse(builtIn);
    error = {QStringLiteral("dropbox_client_required"),
             putgd::strings::storage::dropbox::add_a_dropbox_app_key(),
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
    if (contentLength >= 0) {
        req.setHeader(QNetworkRequest::ContentLengthHeader, contentLength);
        if (bodyDevice && bodyDevice->isSequential()) {
            req.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
        }
    }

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
        return {QStringLiteral("dropbox_transport_unknown"),
                putgd::strings::storage::dropbox_worker_main::couldnt_reach_dropbox_check_your(),
                {{"httpStatus", r.status}}};
    const QString summary = r.errorSummary();
    const QString tag = r.errorTag();
    QJsonObject details{{"httpStatus", r.status}};
    if (!summary.isEmpty()) details["reason"] = summary;
    else if (!tag.isEmpty()) details["reason"] = tag;

    if (r.status == 401)
        return {QStringLiteral("dropbox_auth_failed"),
                putgd::strings::storage::dropbox_worker_main::dropbox_sign_in_expired_was(),
                details};
    if (r.status == 403 || tag == QLatin1String("missing_scope") || summary.contains(QLatin1String("missing_scope"))) {
        if (tag == QLatin1String("missing_scope") || summary.contains(QLatin1String("missing_scope")))
            return {QStringLiteral("dropbox_scope_missing"),
                    putgd::strings::storage::dropbox_worker_main::dropbox_sign_in_is_missing(),
                    details};
        return {QStringLiteral("dropbox_permission_denied"),
                putgd::strings::storage::dropbox_worker_main::dropbox_refused_action_the_in(),
                details};
    }
    if (isInsufficientSpace(r))
        return {QStringLiteral("dropbox_quota_exceeded"),
                putgd::strings::storage::dropbox_worker_main::dropbox_storage_quota_is_full(),
                details};
    if (r.status == 429)
        return {QStringLiteral("dropbox_rate_limited"),
                putgd::strings::storage::dropbox_worker_main::dropbox_rate_limit_reached_wait(),
                details};
    if (isPathNotFound(r))
        return {QStringLiteral("dropbox_not_found"),
                putgd::strings::storage::dropbox_worker_main::the_dropbox_file_folder_was_not(),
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

QJsonObject sessionJsonForProvider(const OAuthSession& s) {
    return {{"refreshToken", s.refreshToken},
            {"accessToken", s.accessToken},
            {"expiresAt", double(s.expiresAt)},
            {"appKey", s.appKey},
            {"tokenUri", s.tokenUri},
            {"revokeUri", s.revokeUri},
            {"accountId", s.accountId},
            {"accountEmail", s.accountEmail},
            {"accountName", s.accountName},
            {"apiOrigin", s.apiOrigin}};
}

bool refreshAccessToken(QNetworkAccessManager& nam, const QString& appKey, OAuthSession& session,
                        int timeoutMs, Error& error, bool* invalidGrant = nullptr) {
    if (invalidGrant) *invalidGrant = false;
    QByteArray form = formEncode({
        {QStringLiteral("client_id"), appKey},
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
        error = {QStringLiteral("dropbox_transport_unknown"),
                 putgd::strings::storage::dropbox_worker_main::couldnt_reach_dropboxs_token_service(),
                 {}};
        return false;
    }
    if (!r.ok()) {
        const QString errCode = r.json["error"].toString();
        if (errCode == QLatin1String("invalid_grant") || errCode == QLatin1String("unauthorized_client") ||
            r.status == 400 || r.status == 401) {
            if (invalidGrant && errCode == QLatin1String("invalid_grant")) *invalidGrant = true;
            error = {QStringLiteral("dropbox_auth_failed"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_sign_in_expired_was(),
                     {{"httpStatus", r.status}, {"reason", errCode}}};
        } else {
            error = {QStringLiteral("dropbox_token_refresh_failed"),
                     putgd::strings::storage::dropbox_worker_main::couldnt_refresh_dropbox_sign_in(),
                     {{"httpStatus", r.status}}};
        }
        return false;
    }
    const QString newAccess = r.json["access_token"].toString();
    if (newAccess.isEmpty()) {
        error = {QStringLiteral("dropbox_protocol"),
                 putgd::strings::storage::dropbox_worker_main::dropboxs_token_service_returned_no(), {}};
        return false;
    }
    if (r.json["scope"].isString() && !r.json["scope"].toString().trimmed().isEmpty() &&
        !scopeSatisfiesRequired(r.json["scope"].toString())) {
        error = {QStringLiteral("dropbox_scope_missing"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_access_scope_was_reduced(), {}};
        return false;
    }
    const qint64 expiresIn = qMax<qint64>(60, parseInt64Field(r.json["expires_in"]).value_or(14400));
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

struct DropboxClient {
    explicit DropboxClient(QNetworkAccessManager& manager) : nam(manager) {}
    QNetworkAccessManager& nam;
    QJsonObject settings;
    QString appKey;
    OAuthSession session;
    bool sessionUpdated = false;
    bool authExpired = false;
    bool mutationStarted = false;
    int connectTimeoutMs = 10000;
    int requestTimeoutMs = 600000;

    QString apiBase() const { return canonicalApiUrl(settings); }
    QString contentBase() const { return contentApiBase(settings); }

    Response rpc(const QString& endpoint, const std::optional<QJsonObject>& arg = std::nullopt, int timeoutOverrideMs = 0) {
        const int timeout = timeoutOverrideMs > 0 ? timeoutOverrideMs : qMin(requestTimeoutMs, 60000);
        const QUrl url(apiBase() + endpoint, QUrl::StrictMode);
        QList<QPair<QByteArray, QByteArray>> h{
            {"Authorization", QByteArray("Bearer ") + session.accessToken.toUtf8()}};
        Response r;
        if (arg) {
            const QByteArray payload = QJsonDocument(*arg).toJson(QJsonDocument::Compact);
            h.emplaceBack("Content-Type", "application/json");
            OneShot dev(payload);
            dev.open(QIODevice::ReadOnly);
            r = performHttp(nam, "POST", url, h, &dev, payload.size(), timeout);
        } else {
            r = performHttp(nam, "POST", url, h, nullptr, 0, timeout);
        }
        if (r.status == 401 && !isCancelled()) authExpired = true;
        return r;
    }

    Response contentPost(const QString& endpoint, const QJsonObject& apiArg, QIODevice* bodyDevice, qint64 contentLength,
                         int timeoutOverrideMs = 0, std::function<void(qint64, qint64)> progress = {}) {
        const int timeout = timeoutOverrideMs > 0 ? timeoutOverrideMs : requestTimeoutMs;
        const QUrl url(contentBase() + endpoint, QUrl::StrictMode);
        const QList<QPair<QByteArray, QByteArray>> h{
            {"Authorization", QByteArray("Bearer ") + session.accessToken.toUtf8()},
            {"Content-Type", "application/octet-stream"},
            {"Dropbox-API-Arg", encodeDropboxApiArg(apiArg)}};
        const Response r = performHttp(nam, "POST", url, h, bodyDevice, contentLength, timeout, std::move(progress));
        if (r.status == 401 && !isCancelled()) authExpired = true;
        return r;
    }
};

struct AccountInfo {
    QString accountId;
    QString accountName;
    QString accountEmail;
};

std::optional<AccountInfo> fetchCurrentAccount(DropboxClient& dc, Error& error) {
    const Response r = dc.rpc(QStringLiteral("/2/users/get_current_account"), std::nullopt, qMax(15000, dc.connectTimeoutMs));
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("dropbox_account_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_read_dropbox_account_information());
        return std::nullopt;
    }
    AccountInfo info;
    info.accountId = r.json["account_id"].toString().trimmed();
    info.accountEmail = r.json["email"].toString().trimmed();
    info.accountName = r.json["name"].toObject()["display_name"].toString().trimmed();
    if (info.accountName.isEmpty()) info.accountName = info.accountEmail;
    if (info.accountId.isEmpty() || !validAccountId(info.accountId)) {
        error = {QStringLiteral("dropbox_protocol"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_returned_no_valid_account(), {}};
        return std::nullopt;
    }
    return info;
}

QJsonArray listAppFolders(DropboxClient& dc, Error& error) {
    QList<QJsonObject> found;
    QString cursor;
    for (int page = 0; page < maxListPages && found.size() < maxFoldersReturned; ++page) {
        if (isCancelled()) { error = stoppedError(); return {}; }
        const Response r = page == 0
            ? dc.rpc(QStringLiteral("/2/files/list_folder"),
                     QJsonObject{{"path", QStringLiteral("")},
                                 {"recursive", false},
                                 {"include_deleted", false},
                                 {"include_mounted_folders", true},
                                 {"limit", 200}},
                     qMax(15000, dc.connectTimeoutMs))
            : dc.rpc(QStringLiteral("/2/files/list_folder/continue"),
                     QJsonObject{{"cursor", cursor}},
                     qMax(15000, dc.connectTimeoutMs));
        if (!r.ok()) {
            error = mapApiError(r, QStringLiteral("dropbox_list_failed"),
                                putgd::strings::storage::dropbox_worker_main::couldnt_list_folders_in_your());
            return {};
        }
        for (const auto& val : r.json["entries"].toArray()) {
            const auto entry = val.toObject();
            if (entry[".tag"].toString() != QLatin1String("folder")) continue;
            const QString pathDisplay = entry["path_display"].toString();
            const QString name = entry["name"].toString();
            if (pathDisplay.isEmpty() || name.isEmpty() || !validFolderPath(pathDisplay)) continue;
            found.append(QJsonObject{{"path", pathDisplay}, {"name", name}, {"id", entry["id"].toString()}});
            if (found.size() >= maxFoldersReturned) break;
        }
        if (!r.json["has_more"].toBool()) break;
        cursor = r.json["cursor"].toString();
        if (cursor.isEmpty()) break;
    }
    std::sort(found.begin(), found.end(), [](const QJsonObject& a, const QJsonObject& b) {
        return QString::compare(a["name"].toString(), b["name"].toString(), Qt::CaseInsensitive) < 0;
    });
    QJsonArray out;
    for (const auto& f : found) out.append(f);
    return out;
}

bool verifyFolder(DropboxClient& dc, const QString& folderPath, QString* liveFolderName, Error& error) {
    if (folderPath.isEmpty()) {
        if (liveFolderName) *liveFolderName = putgd::strings::storage::dropbox_worker_main::app_folder_apps_put_gd();
        return true;
    }
    if (!validFolderPath(folderPath)) {
        error = {QStringLiteral("dropbox_settings_invalid"), putgd::strings::storage::dropbox_worker_main::invalid_dropbox_folder_path(), {}};
        return false;
    }
    const Response r = dc.rpc(QStringLiteral("/2/files/get_metadata"),
                              QJsonObject{{"path", folderPath}, {"include_deleted", false}},
                              qMax(15000, dc.connectTimeoutMs));
    if (isPathNotFound(r)) {
        error = {QStringLiteral("dropbox_folder_unavailable"),
                 putgd::strings::storage::dropbox_worker_main::the_selected_dropbox_folder_was(),
                 {{"folderPath", folderPath}}};
        return false;
    }
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("dropbox_folder_check_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_check_the_selected_dropbox());
        return false;
    }
    if (r.json[".tag"].toString() != QLatin1String("folder")) {
        error = {QStringLiteral("dropbox_folder_unavailable"),
                 putgd::strings::storage::dropbox_worker_main::the_selected_dropbox_path_is_not(),
                 {{"folderPath", folderPath}}};
        return false;
    }
    if (liveFolderName) *liveFolderName = r.json["name"].toString();
    return true;
}

std::optional<StorageReceipt> buildReceipt(const Destination& destination, const QJsonObject& fileObj,
                                           const QString& expectedName, const QString& folderPath,
                                           const QString& accountId, const QString& appNamespace,
                                           const QString& publicationId,
                                           qint64 expectedBytes, const QByteArray& expectedContentHashHex,
                                           const QByteArray& sha256Hex, Error& error) {
    const QString tag = fileObj[".tag"].toString();
    if (!tag.isEmpty() && tag != QLatin1String("file")) {
        error = {QStringLiteral("dropbox_protocol"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_returned_non_file_metadata(), {}};
        return std::nullopt;
    }
    const QString fileId = fileObj["id"].toString().trimmed();
    const QString returnedName = fileObj["name"].toString();
    const QString rev = fileObj["rev"].toString().trimmed();
    const QString pathDisplay = fileObj["path_display"].toString();
    const QString pathLower = fileObj["path_lower"].toString();
    const auto parsedSize = parseInt64Field(fileObj["size"]);
    const QString contentHash = fileObj["content_hash"].toString().toLower();

    if (fileId.isEmpty() || rev.isEmpty() || pathLower.isEmpty() ||
        returnedName.compare(expectedName, Qt::CaseInsensitive) != 0 ||
        !parsedSize || *parsedSize != expectedBytes) {
        error = {QStringLiteral("dropbox_protocol"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_returned_an_unexpected_incomplete(), {}};
        return std::nullopt;
    }
    if (!expectedContentHashHex.isEmpty()) {
        if (contentHash.isEmpty() || contentHash.toLatin1() != expectedContentHashHex) {
            error = {QStringLiteral("dropbox_checksum_mismatch"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_reported_a_different_content(), {}};
            return std::nullopt;
        }
    }

    StorageReceipt receipt;
    receipt.schemaVersion = 1;
    receipt.destination = destination;
    receipt.publicationId = publicationId;
    receipt.concurrencyToken = rev;
    receipt.directUrl = QString();
    QJsonObject ref{
        {"fileId", fileId},
        {"rev", rev},
        {"name", returnedName},
        {"folderPath", folderPath},
        {"pathDisplay", pathDisplay.isEmpty() ? joinDropboxPath(folderPath, returnedName) : pathDisplay},
        {"pathLower", pathLower},
        {"accountId", accountId},
        {"size", double(*parsedSize)},
        {"contentHash", contentHash}};
    if (!appNamespace.isEmpty()) ref["appNamespace"] = appNamespace;
    if (!sha256Hex.isEmpty()) ref["sha256"] = QString::fromLatin1(sha256Hex);
    receipt.objectReference = ref;
    return receipt;
}

bool liveFileMatchesReceipt(const QJsonObject& fileObj, const StorageReceipt& receipt);

enum class ShareLinkVerification { Matched, Changed, Unknown };

// Fail-closed identity verification for Dropbox FileLinkMetadata against a recorded receipt.
// Requires exact immutable file ID match and exact revision match; if Dropbox omits `rev` on
// the link metadata object, performs a post-mutation immutable-ID get_metadata check instead
// of passing open.
ShareLinkVerification verifySharedLinkMatchesReceipt(DropboxClient& dc, const QJsonObject& linkObj,
                                                     const StorageReceipt& receipt, const QString& locator,
                                                     Error& error) {
    const QString expectedId = receipt.objectReference["fileId"].toString().trimmed();
    const QString expectedRev = receipt.concurrencyToken.trimmed();
    if (expectedId.isEmpty() || !expectedId.startsWith(QLatin1String("id:")) || expectedRev.isEmpty()) {
        error = {QStringLiteral("dropbox_protocol"),
                 putgd::strings::storage::dropbox_worker_main::receipt_is_missing_immutable_dropbox(), {}};
        return ShareLinkVerification::Changed;
    }
    const QString linkId = linkObj["id"].toString().trimmed();
    if (linkId.isEmpty() || linkId != expectedId) {
        error = {QStringLiteral("dropbox_file_changed"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_returned_a_share_link(), {}};
        return ShareLinkVerification::Changed;
    }
    const QString linkRev = linkObj["rev"].toString().trimmed();
    if (!linkRev.isEmpty()) {
        if (linkRev != expectedRev) {
            error = {QStringLiteral("dropbox_file_changed"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_returned_a_share_link_2(), {}};
            return ShareLinkVerification::Changed;
        }
        return ShareLinkVerification::Matched;
    }
    // Response omitted `rev`: confirm via immutable-ID get_metadata that the file still matches.
    const Response post = dc.rpc(QStringLiteral("/2/files/get_metadata"),
                                 QJsonObject{{"path", locator}, {"include_deleted", false}},
                                 qMax(15000, dc.connectTimeoutMs));
    if (isPathNotFound(post) || (post.ok() && post.json[".tag"].toString() == QLatin1String("deleted"))) {
        error = {QStringLiteral("dropbox_not_found"),
                 putgd::strings::storage::dropbox_worker_main::the_uploaded_file_is_no(), {}};
        return ShareLinkVerification::Changed;
    }
    if (!post.ok()) {
        error = mapApiError(post, QStringLiteral("dropbox_share_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_confirm_that_the_dropbox());
        return ShareLinkVerification::Unknown;
    }
    if (!liveFileMatchesReceipt(post.json, receipt)) {
        error = {QStringLiteral("dropbox_file_changed"),
                 putgd::strings::storage::dropbox_worker_main::the_file_in_dropbox_changed(), {}};
        return ShareLinkVerification::Changed;
    }
    return ShareLinkVerification::Matched;
}

bool verifySessionBinding(const QJsonObject& ref, const DropboxClient& dc, Error& error) {
    const QString expectedNs = ref["appNamespace"].toString().trimmed();
    if (!expectedNs.isEmpty()) {
        const QString actualNs = appNamespaceHash(dc.session.appKey);
        if (actualNs.isEmpty() || actualNs != expectedNs) {
            error = {QStringLiteral("credential_setup_required"),
                     putgd::strings::storage::dropbox::the_saved_dropbox_session_belongs_4(),
                     {{"reason", QStringLiteral("binding")}}};
            return false;
        }
    }
    const QString expectedAccount = ref["accountId"].toString().trimmed();
    if (!expectedAccount.isEmpty() && dc.session.accountId != expectedAccount) {
        error = {QStringLiteral("credential_setup_required"),
                 putgd::strings::storage::dropbox::the_saved_dropbox_session_belongs_3(),
                 {{"reason", QStringLiteral("binding")}}};
        return false;
    }
    return true;
}

bool liveFileMatchesReceipt(const QJsonObject& fileObj, const StorageReceipt& receipt) {
    if (fileObj[".tag"].toString() != QLatin1String("file")) return false;
    const auto ref = receipt.objectReference;
    const QString expectedId = ref["fileId"].toString();
    if (!expectedId.isEmpty() && fileObj["id"].toString() != expectedId) return false;
    const QString liveRev = fileObj["rev"].toString().trimmed();
    if (liveRev.isEmpty() || liveRev != receipt.concurrencyToken) return false;
    const auto expectedSize = parseInt64Field(ref["size"]);
    const auto liveSize = parseInt64Field(fileObj["size"]);
    if (!expectedSize || !liveSize || *liveSize != *expectedSize) return false;
    const QString expectedHash = ref["contentHash"].toString().toLower();
    const QString liveHash = fileObj["content_hash"].toString().toLower();
    if (expectedHash.isEmpty() || liveHash != expectedHash) return false;
    return true;
}

bool isPublicSharedLink(const QJsonObject& linkObj) {
    const auto lp = linkObj["link_permissions"].toObject();
    const QString resolved = lp["resolved_visibility"].toObject()[".tag"].toString();
    const QString audience = lp["effective_audience"].toObject()[".tag"].toString();
    if (!resolved.isEmpty()) return resolved == QLatin1String("public");
    if (!audience.isEmpty()) return audience == QLatin1String("public");
    return false;
}

bool isValidShareUrl(const QString& raw) {
    const QUrl url(raw, QUrl::StrictMode);
    return url.isValid() && !url.host().isEmpty() &&
           (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http"));
}

// =========================================================================
// RFC 8252 Loopback Browser OAuth2 PKCE Sign-In (Ports 45821..45824)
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

    auto appKeyOpt = resolveAppKey(request["credentials"].toObject()[appKeyKey()].toString(), error);
    if (!appKeyOpt) return {};
    QString appKey = std::move(*appKeyOpt);
    struct KeyWipe { QString& k; ~KeyWipe() { cleanse(k); } } wipeKey{appKey};

    auto verifierOpt = randomBase64Url(32);
    auto stateOpt = randomBase64Url(32);
    if (!verifierOpt || !stateOpt) {
        error = {QStringLiteral("dropbox_crypto_failed"), putgd::strings::storage::common::couldnt_generate_secure_oauth_sign(), {}};
        return {};
    }
    QString codeVerifier = std::move(*verifierOpt);
    QString expectedState = std::move(*stateOpt);
    struct ParamWipe { QString& v; QString& s; ~ParamWipe() { cleanse(v); cleanse(s); } } wipeParams{codeVerifier, expectedState};

    const QString codeChallenge = computePkceChallengeS256(codeVerifier);

    // Bind the first free exact-match registered loopback port in 45821..45824.
    QTcpServer server;
    quint16 boundPort = 0;
    for (quint16 port = redirectPortMin; port <= redirectPortMax; ++port) {
        if (server.listen(QHostAddress::LocalHost, port)) {
            boundPort = port;
            break;
        }
    }
    if (boundPort == 0) {
        error = {QStringLiteral("dropbox_loopback_failed"),
                 putgd::strings::storage::dropbox_worker_main::couldnt_open_any_local_callback(), {}};
        return {};
    }
    const QString redirectUri = QStringLiteral("http://127.0.0.1:%1/callback").arg(boundPort);
    const QByteArray expectedHostIp = QStringLiteral("127.0.0.1:%1").arg(boundPort).toLatin1();
    const QByteArray expectedHostLocal = QStringLiteral("localhost:%1").arg(boundPort).toLatin1();

    QUrl authUrl(authUriFor(destination.settings), QUrl::StrictMode);
    QUrlQuery authQuery;
    authQuery.addQueryItem(QStringLiteral("client_id"), appKey);
    authQuery.addQueryItem(QStringLiteral("redirect_uri"), redirectUri);
    authQuery.addQueryItem(QStringLiteral("response_type"), QStringLiteral("code"));
    authQuery.addQueryItem(QStringLiteral("token_access_type"), QStringLiteral("offline"));
    authQuery.addQueryItem(QStringLiteral("scope"), oauthScope);
    authQuery.addQueryItem(QStringLiteral("code_challenge"), codeChallenge);
    authQuery.addQueryItem(QStringLiteral("code_challenge_method"), QStringLiteral("S256"));
    authQuery.addQueryItem(QStringLiteral("state"), expectedState);
    authUrl.setQuery(authQuery);

    if (!authUrlAllowed(authUrl, destination.settings)) {
        error = {QStringLiteral("dropbox_protocol"), putgd::strings::storage::dropbox_worker_main::generated_dropbox_sign_in_url(), {}};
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
            error = {QStringLiteral("dropbox_signin_cancelled"), putgd::strings::storage::common::sign_in_cancelled(), {}};
            return {};
        }
        if (totalTimer.elapsed() >= signInTimeoutMs) {
            server.close();
            error = {QStringLiteral("dropbox_signin_timeout"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_sign_in_timed_out(), {}};
            return {};
        }
        if (!server.waitForNewConnection(100)) continue;
        while (server.hasPendingConnections()) {
            std::unique_ptr<QTcpSocket> sock(server.nextPendingConnection());
            if (!sock) continue;
            if (!sock->peerAddress().isLoopback()) {
                sock->abort();
                continue;
            }
            if (++requestCount > maxLoopbackRequests) {
                sendHttpHtml(sock.get(), 429, "Too Many Requests",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::too_many_requests_2(),
                                             putgd::strings::storage::common::please_restart_sign_in_in()));
                server.close();
                error = {QStringLiteral("dropbox_signin_failed"),
                         putgd::strings::storage::dropbox_worker_main::too_many_unexpected_callback_requests(), {}};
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
                sendHttpHtml(sock.get(), 400, "Bad Request",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::sign_in_check_failed(),
                                             putgd::strings::storage::common::sign_in_link_didnt_match()));
                continue;
            }

            server.close();
            gotValidCallback = true;

            if (errCount == 1 && !gotErr.isEmpty()) {
                oauthError = gotErr;
                sendHttpHtml(sock.get(), 200, "OK",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::sign_in_not_completed(),
                                             putgd::strings::storage::dropbox_worker_main::dropbox_sign_in_was_cancelled()));
                break;
            }
            if (codeCount != 1 || gotCode.isEmpty()) {
                oauthError = QStringLiteral("missing_code");
                sendHttpHtml(sock.get(), 400, "Bad Request",
                             minimalHtmlPage(QStringLiteral("put.gd"), putgd::strings::storage::common::sign_in_incomplete(),
                                             putgd::strings::storage::dropbox_worker_main::dropbox_didnt_an_authorization_code()));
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
            error = {QStringLiteral("dropbox_signin_denied"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_sign_in_was_cancelled_2(), {}};
        } else {
            error = {QStringLiteral("dropbox_signin_failed"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_sign_in_didnt_complete(), {{"reason", oauthError}}};
        }
        return {};
    }

    // Exchange authorization code + PKCE code_verifier for OAuth tokens (public client, NO client_secret).
    QNetworkAccessManager signInNam;
    signInNam.setCookieJar(new NoCookies);
    DropboxClient dc(signInNam);
    dc.settings = destination.settings;
    dc.appKey = appKey;
    dc.connectTimeoutMs = destination.settings["connectTimeoutMs"].toInt(10000);
    dc.requestTimeoutMs = destination.settings["requestTimeoutMs"].toInt(600000);

    const QString tokenUri = tokenUriFor(destination.settings);
    const QString revokeUri = revokeUriFor(destination.settings);

    QByteArray form = formEncode({
        {QStringLiteral("code"), authCode},
        {QStringLiteral("client_id"), appKey},
        {QStringLiteral("redirect_uri"), redirectUri},
        {QStringLiteral("grant_type"), QStringLiteral("authorization_code")},
        {QStringLiteral("code_verifier"), codeVerifier}});
    cleanse(authCode);

    OneShot tokenBody(form);
    tokenBody.open(QIODevice::ReadOnly);
    const Response tokResp = performHttp(dc.nam, "POST", QUrl(tokenUri, QUrl::StrictMode),
                                         {{"Content-Type", "application/x-www-form-urlencoded"}},
                                         &tokenBody, form.size(), qMax(20000, dc.connectTimeoutMs));
    cleanse(form);

    if (tokResp.aborted) {
        error = {QStringLiteral("dropbox_signin_cancelled"), putgd::strings::storage::common::sign_in_cancelled(), {}};
        return {};
    }
    if (tokResp.transport || !tokResp.ok()) {
        error = {QStringLiteral("dropbox_token_exchange_failed"),
                 putgd::strings::storage::dropbox_worker_main::couldnt_exchange_the_dropbox_authorization(),
                 {{"httpStatus", tokResp.status}, {"reason", tokResp.json["error"].toString()}}};
        return {};
    }

    const QString accessToken = tokResp.json["access_token"].toString();
    const QString refreshToken = tokResp.json["refresh_token"].toString();
    const QString grantedScope = tokResp.json["scope"].toString();
    const qint64 expiresIn = qMax<qint64>(60, parseInt64Field(tokResp.json["expires_in"]).value_or(14400));

    if (accessToken.isEmpty()) {
        error = {QStringLiteral("dropbox_protocol"), putgd::strings::storage::dropbox_worker_main::dropbox_returned_no_access_token(), {}};
        return {};
    }

    dc.session.accessToken = accessToken;
    dc.session.refreshToken = refreshToken;
    dc.session.expiresAt = QDateTime::currentSecsSinceEpoch() + expiresIn;
    dc.session.appKey = appKey;
    dc.session.tokenUri = tokenUri;
    dc.session.revokeUri = revokeUri;
    const QString rawTokenAccountId = tokResp.json["account_id"].toString().trimmed();
    dc.session.accountId = validAccountId(rawTokenAccountId) ? rawTokenAccountId : QString();
    dc.session.apiOrigin = canonicalApiUrl(destination.settings);
    struct SessionWipe { OAuthSession& s; ~SessionWipe() { cleanseSession(s); } } wipeSession{dc.session};

    // Defer revocation of rejected token responses to DropboxProvider so saved/shared grants on
    // the same account are preserved instead of unilaterally revoked by the worker.
    if (!grantedScope.trimmed().isEmpty() && !scopeSatisfiesRequired(grantedScope)) {
        error = {QStringLiteral("dropbox_scope_missing"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_sign_in_didnt_grant(), {}};
        return {{"partialSession", sessionJsonForProvider(dc.session)}};
    }
    if (refreshToken.isEmpty()) {
        error = {QStringLiteral("dropbox_missing_refresh_token"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_didnt_an_offline_refresh(), {}};
        return {{"partialSession", sessionJsonForProvider(dc.session)}};
    }

    const auto acct = fetchCurrentAccount(dc, error);
    if (!acct) return {{"partialSession", sessionJsonForProvider(dc.session)}};

    dc.session.accountId = acct->accountId;
    dc.session.accountEmail = acct->accountEmail;
    dc.session.accountName = acct->accountName;

    Error listErr;
    const QJsonArray folders = listAppFolders(dc, listErr);

    return {{"accountId", acct->accountId},
            {"accountName", acct->accountName},
            {"accountEmail", acct->accountEmail},
            {"folders", folders},
            {"session", sessionJsonForProvider(dc.session)}};
}

// =========================================================================
// Token Refresh & Sign Out
// =========================================================================
QJsonObject handleRefreshToken(const QJsonObject& request, Error& error) {
    const auto destination = Destination::fromJson(request["destination"].toObject());
    if (auto e = validateSettings(destination.settings)) { error = e; return {}; }
    auto appKeyOpt = resolveAppKey(request["credentials"].toObject()[appKeyKey()].toString(), error);
    if (!appKeyOpt) return {};
    auto sessionOpt = parseOAuthSessionJson(request["credentials"].toObject()[oauthSessionKey()].toString());
    if (!sessionOpt) {
        error = {QStringLiteral("credential_setup_required"), putgd::strings::storage::dropbox_worker_main::not_in_to_dropbox(), {}};
        return {};
    }
    QString appKey = std::move(*appKeyOpt);
    OAuthSession session = std::move(*sessionOpt);
    struct Wipe { QString& k; OAuthSession& s; ~Wipe() { cleanse(k); cleanseSession(s); } } wipe{appKey, session};

    if (appKey != session.appKey) {
        error = {QStringLiteral("credential_setup_required"),
                 putgd::strings::storage::dropbox::the_dropbox_app_key_changed(),
                 {{"reason", QStringLiteral("binding")}}};
        return {};
    }

    QNetworkAccessManager nam;
    const int timeoutMs = qMax(15000, destination.settings["connectTimeoutMs"].toInt(10000));
    if (!refreshAccessToken(nam, appKey, session, timeoutMs, error)) return {};
    return {{"updatedSession", sessionJsonForProvider(session)}};
}

QJsonObject handleSignOut(const QJsonObject& request, Error& error) {
    const auto destination = Destination::fromJson(request["destination"].toObject());
    auto sessionOpt = parseOAuthSessionJson(request["credentials"].toObject()[oauthSessionKey()].toString(),
                                            /*allowMissingAccount=*/true);
    if (!sessionOpt) return {{"revoked", false}};
    OAuthSession session = std::move(*sessionOpt);
    // Always refresh/revoke with the App key bound to the saved session, never an unrelated override.
    QString appKey = session.appKey.trimmed();
    if (appKey.isEmpty()) appKey = request["credentials"].toObject()[appKeyKey()].toString().trimmed();
    struct Wipe { QString& k; OAuthSession& s; ~Wipe() { cleanse(k); cleanseSession(s); } } wipe{appKey, session};

    const QString revokeUri = session.revokeUri.isEmpty() ? revokeUriFor(destination.settings) : session.revokeUri;
    const QUrl url(revokeUri, QUrl::StrictMode);
    if (!url.isValid()) return {{"revoked", false}};

    QNetworkAccessManager nam;
    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
    auto callRevoke = [&](const QString& accessToken) -> Response {
        return performHttp(nam, "POST", url,
                           {{"Authorization", QByteArray("Bearer ") + accessToken.toUtf8()}},
                           nullptr, 0, 15000);
    };

    bool needRefresh = session.accessToken.isEmpty() || session.expiresAt <= nowSec + 60;
    if (!needRefresh) {
        const Response r = callRevoke(session.accessToken);
        if (r.ok()) return {{"revoked", true}};
        if (r.status == 401 && r.errorSummary().contains(QLatin1String("expired_access_token"))) {
            needRefresh = true;
        } else if (r.status == 401 && r.errorSummary().contains(QLatin1String("invalid_access_token"))) {
            // Confirm via refresh whether the underlying refresh token is already revoked.
            needRefresh = true;
        } else {
            error = mapApiError(r, QStringLiteral("dropbox_revoke_failed"),
                                putgd::strings::storage::dropbox_worker_main::couldnt_revoke_dropbox_access_on());
            return {{"revoked", false}};
        }
    }

    if (needRefresh) {
        if (session.refreshToken.isEmpty()) {
            error = {QStringLiteral("dropbox_revoke_failed"),
                     putgd::strings::storage::dropbox_worker_main::couldnt_revoke_dropbox_access_without(), {}};
            return {{"revoked", false}};
        }
        Error refreshErr;
        bool invalidGrant = false;
        if (!refreshAccessToken(nam, appKey, session, 15000, refreshErr, &invalidGrant)) {
            if (invalidGrant) return {{"revoked", true}};
            error = refreshErr;
            return {{"revoked", false}};
        }
        const Response r = callRevoke(session.accessToken);
        if (r.ok()) return {{"revoked", true}};
        error = mapApiError(r, QStringLiteral("dropbox_revoke_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_revoke_dropbox_access_on());
        return {{"revoked", false}};
    }
    return {{"revoked", false}};
}

// =========================================================================
// Authenticated Dropbox Operations
// =========================================================================
bool initDropboxClient(const QJsonObject& request, DropboxClient& dc, Destination& destination, Error& error) {
    destination = Destination::fromJson(request["destination"].toObject());
    if (auto e = validateSettings(destination.settings)) { error = e; return false; }
    auto appKeyOpt = resolveAppKey(request["credentials"].toObject()[appKeyKey()].toString(), error);
    if (!appKeyOpt) return false;
    auto sessionOpt = parseOAuthSessionJson(request["credentials"].toObject()[oauthSessionKey()].toString());
    if (!sessionOpt) {
        error = {QStringLiteral("credential_setup_required"), putgd::strings::storage::dropbox_worker_main::not_in_to_dropbox(), {}};
        return false;
    }
    if (*appKeyOpt != sessionOpt->appKey) {
        error = {QStringLiteral("credential_setup_required"),
                 putgd::strings::storage::dropbox::the_dropbox_app_key_changed(),
                 {{"reason", QStringLiteral("binding")}}};
        return false;
    }
    dc.settings = destination.settings;
    dc.appKey = std::move(*appKeyOpt);
    dc.session = std::move(*sessionOpt);
    dc.connectTimeoutMs = destination.settings["connectTimeoutMs"].toInt(10000);
    dc.requestTimeoutMs = destination.settings["requestTimeoutMs"].toInt(600000);
    if (!verifySessionBinding(destination.settings, dc, error) ||
        !verifySessionBinding(destination.binding, dc, error)) {
        return false;
    }
    return true;
}

QJsonObject attachUpdatedSession(const DropboxClient& dc, QJsonObject out) {
    if (dc.sessionUpdated) out["updatedSession"] = sessionJsonForProvider(dc.session);
    if (dc.authExpired && !dc.mutationStarted) out["authExpired"] = true;
    return out;
}

QJsonObject handleInspectAccount(DropboxClient& dc, const Destination& destination, Error& error) {
    const auto acct = fetchCurrentAccount(dc, error);
    if (!acct) return attachUpdatedSession(dc, {});
    const QJsonArray folders = listAppFolders(dc, error);
    if (error) return attachUpdatedSession(dc, {});

    const QString folderPath = destination.settings["folderPath"].toString();
    QString liveFolderName;
    Error folderErr;
    const bool folderValid = verifyFolder(dc, folderPath, &liveFolderName, folderErr);

    return attachUpdatedSession(dc, {
        {"accountId", acct->accountId},
        {"accountName", acct->accountName},
        {"accountEmail", acct->accountEmail},
        {"folders", folders},
        {"folderPath", folderPath},
        {"folderValid", folderValid},
        {"folderName", liveFolderName}});
}

QJsonObject handleCreateFolder(DropboxClient& dc, const QJsonObject& request, Error& error) {
    const QString name = request["name"].toString().trimmed();
    if (!validFileName(name)) {
        error = {QStringLiteral("dropbox_name_invalid"),
                 putgd::strings::storage::common::enter_a_valid_folder_name(), {}};
        return attachUpdatedSession(dc, {});
    }
    const QString parentPath = request["parentPath"].toString().trimmed();
    if (!validFolderPath(parentPath)) {
        error = {QStringLiteral("dropbox_settings_invalid"), putgd::strings::storage::dropbox_worker_main::invalid_parent_folder_path(), {}};
        return attachUpdatedSession(dc, {});
    }
    const QString targetPath = joinDropboxPath(parentPath, name);
    const Response r = dc.rpc(QStringLiteral("/2/files/create_folder_v2"),
                              QJsonObject{{"path", targetPath}, {"autorename", false}});
    if (isPathConflict(r)) {
        error = {QStringLiteral("dropbox_folder_exists"),
                 putgd::strings::storage::dropbox_worker_main::a_file_folder_with_that(), {}};
        return attachUpdatedSession(dc, {});
    }
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("dropbox_create_folder_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_create_the_folder_in());
        return attachUpdatedSession(dc, {});
    }
    const auto meta = r.json["metadata"].toObject();
    const QString pathDisplay = meta["path_display"].toString();
    const QString returnedName = meta["name"].toString();
    if (pathDisplay.isEmpty() || returnedName.isEmpty() || !validFolderPath(pathDisplay)) {
        error = {QStringLiteral("dropbox_protocol"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_returned_an_incomplete_folder(), {}};
        return attachUpdatedSession(dc, {});
    }
    return attachUpdatedSession(dc, {{"folderPath", pathDisplay}, {"folderName", returnedName}, {"created", true}});
}

QJsonObject handleCheckName(DropboxClient& dc, const Destination& destination, const QJsonObject& request, Error& error) {
    const QString candidate = request["candidate"].toString();
    if (!validFileName(candidate)) {
        error = {QStringLiteral("dropbox_name_invalid"), putgd::strings::storage::dropbox_worker_main::invalid_dropbox_file_name(), {}};
        return attachUpdatedSession(dc, {});
    }
    const QString folderPath = destination.settings["folderPath"].toString();
    if (!verifySessionBinding(destination.binding, dc, error)) return attachUpdatedSession(dc, {});
    if (!verifyFolder(dc, folderPath, nullptr, error)) return attachUpdatedSession(dc, {});

    const QString targetPath = joinDropboxPath(folderPath, candidate);
    const Response r = dc.rpc(QStringLiteral("/2/files/get_metadata"),
                              QJsonObject{{"path", targetPath}, {"include_deleted", false}},
                              qMax(15000, dc.connectTimeoutMs));
    if (isPathNotFound(r)) {
        return attachUpdatedSession(dc, {
            {"status", QStringLiteral("absent")},
            {"objectReference", QJsonObject{{"name", candidate},
                                            {"folderPath", folderPath},
                                            {"pathLower", targetPath.toLower()},
                                            {"accountId", dc.session.accountId},
                                            {"appNamespace", appNamespaceHash(dc.session.appKey)}}}});
    }
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("dropbox_name_check_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_check_whether_a_file());
        return attachUpdatedSession(dc, {});
    }
    if (r.json[".tag"].toString() == QLatin1String("deleted")) {
        return attachUpdatedSession(dc, {
            {"status", QStringLiteral("absent")},
            {"objectReference", QJsonObject{{"name", candidate},
                                            {"folderPath", folderPath},
                                            {"pathLower", targetPath.toLower()},
                                            {"accountId", dc.session.accountId},
                                            {"appNamespace", appNamespaceHash(dc.session.appKey)}}}});
    }
    return attachUpdatedSession(dc, {
        {"status", QStringLiteral("present")},
        {"objectReference", QJsonObject{{"fileId", r.json["id"].toString()},
                                        {"name", r.json["name"].toString(candidate)},
                                        {"folderPath", folderPath},
                                        {"pathLower", r.json["path_lower"].toString(targetPath.toLower())},
                                        {"accountId", dc.session.accountId},
                                        {"appNamespace", appNamespaceHash(dc.session.appKey)}}},
        {"concurrencyToken", r.json["rev"].toString()}});
}

QJsonObject uploadSingleShot(DropboxClient& dc, const Destination& destination, const QString& filePath,
                             const QString& candidate, const QString& folderPath,
                             const QString& publicationId, const Hashes& hashes,
                             Error& error, bool& uncertain) {
    const QString targetPath = joinDropboxPath(folderPath, candidate);
    const QJsonObject apiArg{
        {"path", targetPath},
        {"mode", QStringLiteral("add")},
        {"autorename", false},
        {"strict_conflict", true},
        {"mute", false}};

    OneShot body(filePath, 0, hashes.bytes);
    if (!body.open(QIODevice::ReadOnly)) {
        error = {QStringLiteral("artifact_invalid"), putgd::strings::storage::common::couldnt_read_the_upload_file(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }

    stdio.progress(QStringLiteral("uploading"), 0, hashes.bytes);
    const Response r = dc.contentPost(
        QStringLiteral("/2/files/upload"), apiArg, &body, hashes.bytes, dc.requestTimeoutMs,
        [&](qint64 sent, qint64) {
            const qint64 dataSent = qBound<qint64>(0, sent, hashes.bytes);
            stdio.progress(dataSent >= hashes.bytes ? QStringLiteral("finalizing") : QStringLiteral("uploading"),
                           dataSent, hashes.bytes);
        });
    const bool sentAny = body.consumed() > 0 || hashes.bytes == 0;

    if (r.status == 401 && !isCancelled()) {
        dc.authExpired = true;
        uncertain = false;
        error = mapApiError(r, QStringLiteral("dropbox_auth_failed"),
                            putgd::strings::storage::dropbox_worker_main::dropbox_rejected_the_access_token());
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
    if (r.aborted) {
        uncertain = sentAny;
        error = stoppedError();
        return attachUpdatedSession(dc, {{"status", sentAny ? QStringLiteral("unknown") : QStringLiteral("failed")}});
    }
    if (r.transport) {
        uncertain = sentAny;
        error = mapApiError(r, QStringLiteral("dropbox_transport_unknown"),
                            putgd::strings::storage::dropbox_worker_main::the_dropbox_upload_didnt_finish());
        return attachUpdatedSession(dc, {{"status", sentAny ? QStringLiteral("unknown") : QStringLiteral("failed")}});
    }
    if (isPathConflict(r)) {
        error = {QStringLiteral("name_collision"),
                 putgd::strings::storage::dropbox_worker_main::a_file_with_that_name(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("collision")}});
    }
    if (!r.ok()) {
        const bool serverAmbiguous = sentAny && r.status >= 500;
        uncertain = serverAmbiguous;
        error = mapApiError(r, QStringLiteral("dropbox_upload_failed"),
                            putgd::strings::storage::dropbox_worker_main::dropbox_refused_the_upload());
        return attachUpdatedSession(dc, {{"status", serverAmbiguous ? QStringLiteral("unknown") : QStringLiteral("failed")}});
    }

    const auto receipt = buildReceipt(destination, r.json, candidate, folderPath, dc.session.accountId,
                                      appNamespaceHash(dc.session.appKey),
                                      publicationId, hashes.bytes, hashes.contentHashHex, hashes.sha256Hex, error);
    if (!receipt) {
        uncertain = true;
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
    }
    stdio.progress(QStringLiteral("finalizing"), hashes.bytes, hashes.bytes);
    return attachUpdatedSession(dc, {{"status", QStringLiteral("uploaded")}, {"receipt", receipt->toJson()}});
}

QJsonObject uploadResumable(DropboxClient& dc, const Destination& destination, const QString& filePath,
                            const QString& candidate, const QString& folderPath,
                            const QString& publicationId, const Hashes& hashes, const QJsonObject& resume,
                            qint64 chunkBytes, Error& error, bool& uncertain) {
    // Production default is 8 MiB (4 MiB-aligned); allow smaller test chunk sizes down to 16 KiB.
    chunkBytes = qMax<qint64>(16 * 1024, chunkBytes);
    if (chunkBytes >= chunkGranularityBytes) {
        chunkBytes = (chunkBytes / chunkGranularityBytes) * chunkGranularityBytes;
    }
    const QString targetPath = joinDropboxPath(folderPath, candidate);
    const QString appNamespace = appNamespaceHash(dc.session.appKey);
    const auto resumeJournal = [&](const QString& sid, qint64 off) {
        QJsonObject j{{"sessionId", sid}, {"offset", double(off)}, {"publicationId", publicationId}};
        if (!appNamespace.isEmpty()) j["appNamespace"] = appNamespace;
        if (!dc.session.accountId.isEmpty()) j["accountId"] = dc.session.accountId;
        return j;
    };

    if (!verifySessionBinding(resume, dc, error)) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }

    QString sessionId = resume["sessionId"].toString();
    qint64 offset = qBound<qint64>(0, parseInt64Field(resume["offset"]).value_or(0), hashes.bytes);

    // If resuming from a durable checkpoint, probe the session with a 0-byte append_v2 to verify
    // or recover the server's exact offset cleanly.
    if (!sessionId.isEmpty()) {
        OneShot emptyBody(QByteArray{});
        emptyBody.open(QIODevice::ReadOnly);
        const Response probe = dc.contentPost(
            QStringLiteral("/2/files/upload_session/append_v2"),
            QJsonObject{{"cursor", QJsonObject{{"session_id", sessionId}, {"offset", double(offset)}}},
                        {"close", false}},
            &emptyBody, 0, qMax(15000, dc.connectTimeoutMs));
        if (probe.ok()) {
            // offset confirmed
        } else if (const auto correct = extractIncorrectOffset(probe)) {
            if (*correct >= 0 && *correct <= hashes.bytes) {
                if (*correct != offset) {
                    offset = *correct;
                    if (auto cpErr = checkpoint(resumeJournal(sessionId, offset))) {
                        uncertain = true;
                        error = cpErr;
                        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
                    }
                }
            } else {
                uncertain = true;
                error = {QStringLiteral("dropbox_protocol"),
                         putgd::strings::storage::dropbox_worker_main::dropbox_returned_an_invalid_resume(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
            }
        } else if (isSessionNotFoundOrClosed(probe)) {
            // Session expired or gone: safe to start fresh.
            sessionId.clear();
            offset = 0;
        } else if (probe.status == 401 && !isCancelled()) {
            dc.authExpired = true;
            uncertain = false;
            error = mapApiError(probe, QStringLiteral("dropbox_auth_failed"),
                                putgd::strings::storage::dropbox_worker_main::dropbox_rejected_the_access_token_2());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        } else {
            uncertain = true;
            error = mapApiError(probe, QStringLiteral("dropbox_transport_unknown"),
                                putgd::strings::storage::dropbox_worker_main::couldnt_check_the_progress_of());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
        }
    }

    if (sessionId.isEmpty()) {
        const qint64 firstLen = qMin(chunkBytes, hashes.bytes);
        OneShot firstBody(filePath, 0, firstLen);
        if (!firstBody.open(QIODevice::ReadOnly)) {
            error = {QStringLiteral("artifact_invalid"), putgd::strings::storage::common::couldnt_read_the_upload_file(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        }
        stdio.progress(QStringLiteral("uploading"), 0, hashes.bytes);
        const Response started = dc.contentPost(
            QStringLiteral("/2/files/upload_session/start"),
            QJsonObject{{"close", false}},
            &firstBody, firstLen, dc.requestTimeoutMs,
            [&](qint64 sent, qint64) {
                stdio.progress(QStringLiteral("uploading"), qMin(hashes.bytes, sent), hashes.bytes);
            });
        if (started.status == 401 && !isCancelled()) {
            dc.authExpired = true;
            uncertain = false;
            error = mapApiError(started, QStringLiteral("dropbox_auth_failed"),
                                putgd::strings::storage::dropbox_worker_main::dropbox_rejected_the_access_token());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        }
        if (!started.ok() || started.json["session_id"].toString().isEmpty()) {
            error = started.ok()
                        ? Error{QStringLiteral("dropbox_protocol"), putgd::strings::storage::dropbox_worker_main::dropbox_returned_no_upload_session(), {}}
                        : mapApiError(started, QStringLiteral("dropbox_upload_failed"),
                                      putgd::strings::storage::dropbox_worker_main::couldnt_start_the_resumable_dropbox());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        }
        sessionId = started.json["session_id"].toString();
        offset = firstLen;
        dc.mutationStarted = true;
        if (auto cpErr = checkpoint(resumeJournal(sessionId, offset))) {
            error = cpErr;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        }
    }

    dc.mutationStarted = true;
    int noProgressAttempts = 0;

    for (;;) {
        while (offset < hashes.bytes) {
            if (isCancelled()) {
                uncertain = false;
                error = stoppedError();
                return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
            }
            const qint64 len = qMin(chunkBytes, hashes.bytes - offset);
            OneShot chunkDev(filePath, offset, len);
            if (!chunkDev.open(QIODevice::ReadOnly)) {
                error = {QStringLiteral("artifact_invalid"), putgd::strings::storage::common::couldnt_read_the_upload_file(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
            }
            stdio.progress(QStringLiteral("uploading"), offset, hashes.bytes);

            const Response r = dc.contentPost(
                QStringLiteral("/2/files/upload_session/append_v2"),
                QJsonObject{{"cursor", QJsonObject{{"session_id", sessionId}, {"offset", double(offset)}}},
                            {"close", false}},
                &chunkDev, len, dc.requestTimeoutMs,
                [&](qint64 sent, qint64) {
                    stdio.progress(QStringLiteral("uploading"), qMin(hashes.bytes, offset + sent), hashes.bytes);
                });

            if (r.aborted) {
                uncertain = false;
                error = stoppedError();
                return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
            }
            if (r.ok()) {
                offset += len;
                noProgressAttempts = 0;
                if (auto cpErr = checkpoint(resumeJournal(sessionId, offset))) {
                    error = cpErr;
                    uncertain = true;
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
                }
                continue;
            }
            if (const auto correct = extractIncorrectOffset(r)) {
                if (*correct < 0 || *correct > hashes.bytes) {
                    uncertain = true;
                    error = {QStringLiteral("dropbox_protocol"), putgd::strings::storage::dropbox_worker_main::dropbox_returned_an_invalid_resume_2(), {}};
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
                }
                if (*correct <= offset && ++noProgressAttempts > 3) {
                    uncertain = true;
                    error = {QStringLiteral("dropbox_upload_stalled"),
                             putgd::strings::storage::dropbox_worker_main::dropbox_didnt_advance_the_resumable(), {}};
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
                }
                if (*correct > offset) noProgressAttempts = 0;
                offset = *correct;
                if (auto cpErr = checkpoint(resumeJournal(sessionId, offset))) {
                    uncertain = true;
                    error = cpErr;
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
                }
                continue;
            }
            if (r.status == 401 && !isCancelled()) {
                dc.authExpired = true;
                uncertain = true;
                error = mapApiError(r, QStringLiteral("dropbox_auth_failed"),
                                    putgd::strings::storage::dropbox_worker_main::dropbox_rejected_the_access_token_3());
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
            }
            if (r.transport || r.status == 429 || r.status >= 500) {
                if (++noProgressAttempts <= 3 && !isCancelled()) {
                    OneShot emptyBody(QByteArray{});
                    emptyBody.open(QIODevice::ReadOnly);
                    const Response probe = dc.contentPost(
                        QStringLiteral("/2/files/upload_session/append_v2"),
                        QJsonObject{{"cursor", QJsonObject{{"session_id", sessionId}, {"offset", double(offset)}}},
                                    {"close", false}},
                        &emptyBody, 0, qMax(15000, dc.connectTimeoutMs));
                    if (probe.ok()) continue;
                    if (const auto correct = extractIncorrectOffset(probe); correct && *correct >= 0 && *correct <= hashes.bytes) {
                        if (*correct > offset) noProgressAttempts = 0;
                        offset = *correct;
                        if (auto cpErr = checkpoint(resumeJournal(sessionId, offset))) {
                            uncertain = true;
                            error = cpErr;
                            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
                        }
                        continue;
                    }
                }
                uncertain = true;
                error = mapApiError(r, QStringLiteral("dropbox_transport_unknown"),
                                    putgd::strings::storage::dropbox_worker_main::the_resumable_dropbox_upload_was());
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
            }
            uncertain = false;
            error = mapApiError(r, QStringLiteral("dropbox_upload_failed"),
                                putgd::strings::storage::dropbox_worker_main::dropbox_refused_the_resumable_upload());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
        }

        // All bytes appended: commit atomically with upload_session/finish.
        stdio.progress(QStringLiteral("finalizing"), hashes.bytes, hashes.bytes);
        OneShot emptyBody(QByteArray{});
        emptyBody.open(QIODevice::ReadOnly);
        const Response fin = dc.contentPost(
            QStringLiteral("/2/files/upload_session/finish"),
            QJsonObject{
                {"cursor", QJsonObject{{"session_id", sessionId}, {"offset", double(hashes.bytes)}}},
                {"commit", QJsonObject{
                    {"path", targetPath},
                    {"mode", QStringLiteral("add")},
                    {"autorename", false},
                    {"strict_conflict", true},
                    {"mute", false}}}},
            &emptyBody, 0, dc.requestTimeoutMs);

        if (fin.ok()) {
            const auto receipt = buildReceipt(destination, fin.json, candidate, folderPath, dc.session.accountId,
                                              appNamespaceHash(dc.session.appKey),
                                              publicationId, hashes.bytes, hashes.contentHashHex, hashes.sha256Hex, error);
            if (!receipt) {
                uncertain = true;
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
            }
            return attachUpdatedSession(dc, {{"status", QStringLiteral("uploaded")}, {"receipt", receipt->toJson()}});
        }
        if (isPathConflict(fin)) {
            error = {QStringLiteral("name_collision"),
                     putgd::strings::storage::dropbox_worker_main::a_file_with_that_name(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("collision")}});
        }
        if (const auto correct = extractIncorrectOffset(fin)) {
            if (*correct >= 0 && *correct < hashes.bytes && ++noProgressAttempts <= 3) {
                offset = *correct;
                if (auto cpErr = checkpoint(resumeJournal(sessionId, offset))) {
                    uncertain = true;
                    error = cpErr;
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
                }
                continue;
            }
            uncertain = true;
            error = {QStringLiteral("dropbox_upload_stalled"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_reported_an_unexpected_offset(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
        }
        if (fin.aborted || fin.transport || fin.status >= 500 || fin.status == 401) {
            if (fin.status == 401 && !isCancelled()) dc.authExpired = true;
            uncertain = true;
            error = mapApiError(fin, QStringLiteral("dropbox_transport_unknown"),
                                putgd::strings::storage::dropbox_worker_main::couldnt_confirm_whether_dropbox_finished());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
        }
        uncertain = false;
        error = mapApiError(fin, QStringLiteral("dropbox_upload_failed"),
                            putgd::strings::storage::dropbox_worker_main::dropbox_refused_to_commit_the());
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
}

QJsonObject handleUpload(DropboxClient& dc, const Destination& destination, const QJsonObject& request,
                         Error& error, bool& uncertain) {
    const auto artifact = Artifact::fromJson(request["artifact"].toObject());
    const QString candidate = request["candidate"].toString();
    const QString publicationId = request["publicationId"].toString();
    const QString condition = request["condition"].toString();
    const QString folderPath = destination.settings["folderPath"].toString();

    if (condition != QLatin1String("absent")) {
        error = {QStringLiteral("unsupported_capability"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_uploads_dont_overwrite_an(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
    if (!validFileName(candidate) || publicationId.isEmpty()) {
        error = {QStringLiteral("dropbox_name_invalid"), putgd::strings::storage::common::invalid_upload_filename_publication_id(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
    if (!verifySessionBinding(destination.binding, dc, error) ||
        !verifySessionBinding(request["objectReference"].toObject(), dc, error) ||
        !verifySessionBinding(request["resume"].toObject(), dc, error)) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
    if (!verifyFolder(dc, folderPath, nullptr, error)) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }

    stdio.progress(QStringLiteral("preparing"), 0, artifact.bytes);
    const auto hashes = hashFile(artifact.path);
    if (!hashes) {
        error = isCancelled()
                    ? stoppedError()
                    : Error{QStringLiteral("artifact_invalid"), putgd::strings::storage::common::couldnt_read_the_upload_file(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }
    if (hashes->bytes != artifact.bytes ||
        (!artifact.sha256.isEmpty() && QString::fromLatin1(hashes->sha256Hex) != artifact.sha256.toLower())) {
        error = {QStringLiteral("artifact_changed"), putgd::strings::storage::common::the_staged_file_changed_before(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}});
    }

    const auto policyObj = request["policy"].toObject();
    const qint64 threshold = qMax<qint64>(1, qint64(policyObj["resumableThresholdBytes"].toDouble(double(singleShotThresholdBytes))));
    const qint64 chunkBytes = qMax<qint64>(16 * 1024, qint64(policyObj["chunkBytes"].toDouble(double(8LL * 1024 * 1024))));

    if (hashes->bytes <= threshold) {
        return uploadSingleShot(dc, destination, artifact.path, candidate, folderPath,
                                publicationId, *hashes, error, uncertain);
    }
    return uploadResumable(dc, destination, artifact.path, candidate, folderPath,
                           publicationId, *hashes, request["resume"].toObject(),
                           chunkBytes, error, uncertain);
}

QString receiptFileId(const StorageReceipt& receipt) {
    const QString fileId = receipt.objectReference["fileId"].toString().trimmed();
    if (fileId.startsWith(QLatin1String("id:")) && fileId.size() > 3) return fileId;
    return {};
}

QJsonObject handleStat(DropboxClient& dc, const QJsonObject& request, Error& error) {
    const auto receipt = StorageReceipt::fromJson(request["receipt"].toObject());
    if (!verifySessionBinding(receipt.destination.binding, dc, error) ||
        !verifySessionBinding(receipt.objectReference, dc, error)) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}});
    }
    const QString locator = receiptFileId(receipt);
    if (locator.isEmpty()) {
        error = {QStringLiteral("dropbox_protocol"), putgd::strings::storage::dropbox_worker_main::receipt_is_missing_an_immutable(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}});
    }
    const Response r = dc.rpc(QStringLiteral("/2/files/get_metadata"),
                              QJsonObject{{"path", locator}, {"include_deleted", false}},
                              qMax(15000, dc.connectTimeoutMs));
    if (isPathNotFound(r) || (r.ok() && r.json[".tag"].toString() == QLatin1String("deleted"))) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("missing")}, {"receipt", receipt.toJson()}});
    }
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("dropbox_stat_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_inspect_the_file_in());
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}});
    }
    const QString status = liveFileMatchesReceipt(r.json, receipt) ? QStringLiteral("own") : QStringLiteral("foreign");
    return attachUpdatedSession(dc, {{"status", status}, {"receipt", receipt.toJson()}});
}

QJsonObject handleReconcile(DropboxClient& dc, const Destination& destination, const QJsonObject& request, Error& error) {
    if (!verifySessionBinding(destination.binding, dc, error) ||
        !verifySessionBinding(request["objectReference"].toObject(), dc, error) ||
        !verifySessionBinding(request["resume"].toObject(), dc, error)) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
    }
    const auto artifact = Artifact::fromJson(request["artifact"].toObject());
    const QString candidate = request["candidate"].toString();
    const QString publicationId = request["publicationId"].toString();
    const QString folderPath = destination.settings["folderPath"].toString();
    if (!validFileName(candidate) || publicationId.isEmpty()) {
        error = {QStringLiteral("dropbox_protocol"), putgd::strings::storage::dropbox_worker_main::missing_filename_publication_id_reconciliation(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
    }

    const auto hashes = hashFile(artifact.path);
    if (!hashes) {
        error = isCancelled()
                    ? stoppedError()
                    : Error{QStringLiteral("artifact_invalid"), putgd::strings::storage::common::couldnt_read_the_staged_file(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
    }

    const QString targetPath = joinDropboxPath(folderPath, candidate);
    const Response r = dc.rpc(QStringLiteral("/2/files/get_metadata"),
                              QJsonObject{{"path", targetPath}, {"include_deleted", false}},
                              qMax(15000, dc.connectTimeoutMs));
    if (isPathNotFound(r) || (r.ok() && r.json[".tag"].toString() == QLatin1String("deleted"))) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("missing")}});
    }
    if (!r.ok()) {
        error = mapApiError(r, QStringLiteral("dropbox_reconcile_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_check_whether_the_upload());
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
    }
    // Dropbox App Folder files carry no publication-specific server metadata: matching size and
    // content_hash alone cannot distinguish our publication from an independently uploaded identical
    // file. A mismatching file is definitely foreign; a matching file stays unknown so we never
    // adopt a foreign file into History and later delete it.
    const auto liveSize = parseInt64Field(r.json["size"]);
    const QString liveHash = r.json["content_hash"].toString().toLower();
    if (r.json[".tag"].toString() != QLatin1String("file") ||
        !liveSize || *liveSize != hashes->bytes ||
        liveHash.isEmpty() || liveHash.toLatin1() != hashes->contentHashHex) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("foreign")}});
    }
    error = {QStringLiteral("publication_unknown"),
             putgd::strings::storage::dropbox_worker_main::a_matching_file_already_exists(),
             {}};
    return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}});
}

bool listDirectSharedLinks(DropboxClient& dc, const QString& locator, QJsonArray& linksOut, Error& error) {
    linksOut = {};
    QString cursor;
    for (int page = 0; page < maxListPages; ++page) {
        if (isCancelled()) { error = stoppedError(); return false; }
        QJsonObject arg{{"path", locator}, {"direct_only", true}};
        if (!cursor.isEmpty()) arg["cursor"] = cursor;
        const Response r = dc.rpc(QStringLiteral("/2/sharing/list_shared_links"), arg, qMax(15000, dc.connectTimeoutMs));
        if (!r.ok()) {
            error = mapApiError(r, QStringLiteral("dropbox_share_failed"),
                                putgd::strings::storage::dropbox_worker_main::couldnt_list_dropbox_share_links());
            return false;
        }
        if (!r.json.contains(QStringLiteral("links")) || !r.json[QStringLiteral("links")].isArray() ||
            !r.json.contains(QStringLiteral("has_more")) || !r.json[QStringLiteral("has_more")].isBool()) {
            error = {QStringLiteral("dropbox_protocol"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_returned_a_malformed_share(), {}};
            return false;
        }
        const QJsonArray pageLinks = r.json[QStringLiteral("links")].toArray();
        for (const auto& l : pageLinks) {
            if (!l.isObject()) {
                error = {QStringLiteral("dropbox_protocol"),
                         putgd::strings::storage::dropbox_worker_main::dropbox_returned_an_invalid_share(), {}};
                return false;
            }
            linksOut.append(l);
        }
        if (!r.json[QStringLiteral("has_more")].toBool()) return true;
        if (!r.json[QStringLiteral("cursor")].isString() || r.json[QStringLiteral("cursor")].toString().isEmpty()) {
            error = {QStringLiteral("dropbox_protocol"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_reported_more_share_links(), {}};
            return false;
        }
        cursor = r.json[QStringLiteral("cursor")].toString();
    }
    error = {QStringLiteral("dropbox_share_failed"),
             putgd::strings::storage::dropbox_worker_main::dropbox_returned_too_many_shared(), {}};
    return false;
}

QJsonObject handleShare(DropboxClient& dc, const QJsonObject& request, Error& error, bool& uncertain) {
    auto receipt = StorageReceipt::fromJson(request["receipt"].toObject());
    const auto options = request["options"].toObject();
    const auto action = options["action"].toString();
    auto progress = request["progress"].toObject();
    if (!verifySessionBinding(receipt.destination.binding, dc, error) ||
        !verifySessionBinding(receipt.objectReference, dc, error)) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }
    const QString locator = receiptFileId(receipt);
    if (locator.isEmpty() || receipt.concurrencyToken.trimmed().isEmpty()) {
        error = {QStringLiteral("unsupported_capability"), putgd::strings::storage::dropbox_worker_main::receipt_is_missing_an_immutable_2(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}});
    }

    // Verify live file still exists and matches this receipt before any sharing action.
    const Response live = dc.rpc(QStringLiteral("/2/files/get_metadata"),
                                 QJsonObject{{"path", locator}, {"include_deleted", false}},
                                 qMax(15000, dc.connectTimeoutMs));
    if (isPathNotFound(live) || (live.ok() && live.json[".tag"].toString() == QLatin1String("deleted"))) {
        error = {QStringLiteral("dropbox_not_found"), putgd::strings::storage::dropbox_worker_main::the_uploaded_file_is_no(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }
    if (!live.ok()) {
        error = mapApiError(live, QStringLiteral("dropbox_share_failed"), putgd::strings::storage::dropbox_worker_main::couldnt_verify_the_file_in());
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }
    if (!liveFileMatchesReceipt(live.json, receipt)) {
        error = {QStringLiteral("dropbox_file_changed"), putgd::strings::storage::dropbox_worker_main::the_file_in_dropbox_changed(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }
    // Always address sharing endpoints by the immutable file ID (locator), never the mutable path.
    const QString recordedUrl = progress["shareUrl"].toString();

    const auto findLinkByUrl = [](const QJsonArray& links, const QString& url) -> std::optional<QJsonObject> {
        for (const auto& v : links) {
            const auto o = v.toObject();
            if (!url.isEmpty() && o["url"].toString() == url) return o;
        }
        return std::nullopt;
    };

    if (action == QLatin1String("create")) {
        if (!recordedUrl.isEmpty()) {
            QJsonArray links;
            if (listDirectSharedLinks(dc, locator, links, error)) {
                const auto found = findLinkByUrl(links, recordedUrl);
                if (found && isPublicSharedLink(*found)) {
                    Error verifyErr;
                    const auto check = verifySharedLinkMatchesReceipt(dc, *found, receipt, locator, verifyErr);
                    if (check == ShareLinkVerification::Matched) {
                        receipt.directUrl = recordedUrl;
                        return attachUpdatedSession(dc, {{"status", QStringLiteral("shared")}, {"receipt", receipt.toJson()}, {"progress", progress}});
                    }
                    error = verifyErr;
                    return attachUpdatedSession(dc, {{"status", check == ShareLinkVerification::Unknown ? QStringLiteral("unknown") : QStringLiteral("failed")},
                                                     {"receipt", receipt.toJson()}, {"progress", progress}});
                }
            } else {
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
        }

        dc.mutationStarted = true;
        const QJsonObject createIntent{{"phase", QStringLiteral("create_intent")}, {"fileId", locator}};
        if (auto cpErr = checkpoint(createIntent)) {
            error = cpErr;
            const QString status = recordedUrl.isEmpty() ? QStringLiteral("private") : QStringLiteral("unknown");
            return attachUpdatedSession(dc, {{"status", status}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        progress = createIntent;

        const Response created = dc.rpc(
            QStringLiteral("/2/sharing/create_shared_link_with_settings"),
            QJsonObject{{"path", locator},
                        {"settings", QJsonObject{{"requested_visibility", QStringLiteral("public")}}}});

        QString shareUrl;
        bool publicLink = false;
        if (created.transport || created.aborted || created.status >= 500 || created.status == 429 || created.status == 401) {
            uncertain = true;
            error = mapApiError(created, QStringLiteral("dropbox_share_failed"),
                                putgd::strings::storage::dropbox_worker_main::couldnt_confirm_whether_dropbox_created());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        if (created.ok()) {
            shareUrl = created.json["url"].toString().trimmed();
            Error verifyErr;
            const auto check = verifySharedLinkMatchesReceipt(dc, created.json, receipt, locator, verifyErr);
            if (check != ShareLinkVerification::Matched) {
                uncertain = true;
                if (!shareUrl.isEmpty()) {
                    progress = QJsonObject{{"phase", QStringLiteral("create_intent")}, {"fileId", locator}, {"shareUrl", shareUrl}};
                    checkpoint(progress);
                }
                error = verifyErr;
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
            publicLink = isPublicSharedLink(created.json);
            if (!publicLink && !shareUrl.isEmpty()) {
                // Unexpected visibility (e.g. team policy overrode public): revoke and verify absence
                // before claiming private; otherwise report unknown so the active link isn't hidden.
                CancelShield shield;
                const Response rev = dc.rpc(QStringLiteral("/2/sharing/revoke_shared_link"),
                                            QJsonObject{{"url", shareUrl}}, 15000);
                bool confirmedClean = false;
                if (rev.ok() || isSharedLinkNotFound(rev)) {
                    QJsonArray afterLinks;
                    Error listErr;
                    if (listDirectSharedLinks(dc, locator, afterLinks, listErr) &&
                        !findLinkByUrl(afterLinks, shareUrl).has_value() && afterLinks.isEmpty()) {
                        confirmedClean = true;
                    }
                }
                if (confirmedClean) {
                    error = {QStringLiteral("dropbox_share_policy_restricted"),
                             putgd::strings::storage::dropbox_worker_main::dropbox_didnt_allow_a_share(), {}};
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("private")}, {"receipt", receipt.toJson()}, {"progress", QJsonObject{}}});
                }
                uncertain = true;
                progress = QJsonObject{{"phase", QStringLiteral("create_intent")}, {"fileId", locator}, {"shareUrl", shareUrl}};
                checkpoint(progress);
                error = {QStringLiteral("dropbox_share_policy_restricted"),
                         putgd::strings::storage::dropbox_worker_main::dropbox_created_a_non_share(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
        } else if (isSharedLinkAlreadyExists(created)) {
            QJsonArray links;
            if (!listDirectSharedLinks(dc, locator, links, error)) {
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
            Error lastVerifyErr;
            for (const auto& v : links) {
                const auto o = v.toObject();
                const QString u = o["url"].toString().trimmed();
                if (isValidShareUrl(u) && isPublicSharedLink(o)) {
                    Error verifyErr;
                    const auto check = verifySharedLinkMatchesReceipt(dc, o, receipt, locator, verifyErr);
                    if (check == ShareLinkVerification::Matched) {
                        shareUrl = u;
                        publicLink = true;
                        break;
                    }
                    lastVerifyErr = verifyErr;
                }
            }
            if (shareUrl.isEmpty()) {
                error = lastVerifyErr
                            ? lastVerifyErr
                            : Error{QStringLiteral("dropbox_share_policy_restricted"),
                                    putgd::strings::storage::dropbox_worker_main::a_dropbox_link_already_exists(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
        } else {
            error = mapApiError(created, QStringLiteral("dropbox_share_failed"),
                                putgd::strings::storage::dropbox_worker_main::dropbox_refused_to_create_a());
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")}, {"receipt", receipt.toJson()}, {"progress", QJsonObject{}}});
        }

        if (!isValidShareUrl(shareUrl) || !publicLink) {
            error = {QStringLiteral("dropbox_protocol"),
                     putgd::strings::storage::dropbox_worker_main::dropbox_returned_an_invalid_share_2(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }

        progress = QJsonObject{{"shareUrl", shareUrl}};
        if (auto cpErr = checkpoint(progress)) {
            error = cpErr;
            uncertain = true;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        receipt.directUrl = shareUrl;
        return attachUpdatedSession(dc, {{"status", QStringLiteral("shared")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }

    if (action == QLatin1String("inspect")) {
        QJsonArray links;
        if (!listDirectSharedLinks(dc, locator, links, error)) {
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        if (!recordedUrl.isEmpty()) {
            const auto found = findLinkByUrl(links, recordedUrl);
            if (found) {
                if (isPublicSharedLink(*found)) {
                    Error verifyErr;
                    const auto check = verifySharedLinkMatchesReceipt(dc, *found, receipt, locator, verifyErr);
                    if (check == ShareLinkVerification::Matched) {
                        receipt.directUrl = recordedUrl;
                        return attachUpdatedSession(dc, {{"status", QStringLiteral("shared")}, {"receipt", receipt.toJson()}, {"progress", progress}});
                    }
                    error = verifyErr;
                    return attachUpdatedSession(dc, {{"status", check == ShareLinkVerification::Unknown ? QStringLiteral("unknown") : QStringLiteral("failed")},
                                                     {"receipt", receipt.toJson()}, {"progress", progress}});
                }
                error = {QStringLiteral("dropbox_share_policy_restricted"),
                         putgd::strings::storage::dropbox_worker_main::the_recorded_dropbox_share_link(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")},
                                                 {"receipt", receipt.toJson()},
                                                 {"progress", progress}});
            }
            if (!links.isEmpty()) {
                error = {QStringLiteral("dropbox_share_ambiguous"),
                         putgd::strings::storage::dropbox_worker_main::another_dropbox_share_link_is(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")},
                                                 {"receipt", receipt.toJson()},
                                                 {"progress", QJsonObject{}},
                                                 {"forgetShareUrl", recordedUrl}});
            }
            receipt.directUrl.clear();
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")},
                                             {"receipt", receipt.toJson()},
                                             {"progress", QJsonObject{}},
                                             {"forgetShareUrl", recordedUrl}});
        }
        if (links.isEmpty()) {
            receipt.directUrl.clear();
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")}, {"receipt", receipt.toJson()}, {"progress", QJsonObject{}}});
        }
        if (links.size() == 1 && progress["phase"].toString() == QLatin1String("create_intent")) {
            const auto o = links.first().toObject();
            const QString u = o["url"].toString().trimmed();
            if (isValidShareUrl(u) && isPublicSharedLink(o)) {
                Error verifyErr;
                const auto check = verifySharedLinkMatchesReceipt(dc, o, receipt, locator, verifyErr);
                if (check == ShareLinkVerification::Matched) {
                    progress = QJsonObject{{"shareUrl", u}};
                    receipt.directUrl = u;
                    return attachUpdatedSession(dc, {{"status", QStringLiteral("shared")}, {"receipt", receipt.toJson()}, {"progress", progress}});
                }
                error = verifyErr;
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
        }
        error = {QStringLiteral("dropbox_share_ambiguous"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_reports_a_share_link(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
    }

    if (action == QLatin1String("revoke")) {
        if (recordedUrl.isEmpty()) {
            error = {QStringLiteral("dropbox_share_unknown"),
                     putgd::strings::storage::dropbox_worker_main::put_gd_has_no_recorded(), {}};
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        QJsonArray links;
        if (!listDirectSharedLinks(dc, locator, links, error)) {
            return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        const auto found = findLinkByUrl(links, recordedUrl);
        if (!found) {
            if (!links.isEmpty()) {
                error = {QStringLiteral("dropbox_share_ambiguous"),
                         putgd::strings::storage::dropbox_worker_main::put_gds_recorded_share_link(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")},
                                                 {"receipt", receipt.toJson()},
                                                 {"progress", QJsonObject{}},
                                                 {"forgetShareUrl", recordedUrl}});
            }
            receipt.directUrl.clear();
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")},
                                             {"receipt", receipt.toJson()},
                                             {"progress", QJsonObject{}},
                                             {"forgetShareUrl", recordedUrl}});
        }
        {
            Error verifyErr;
            const auto check = verifySharedLinkMatchesReceipt(dc, *found, receipt, locator, verifyErr);
            if (check != ShareLinkVerification::Matched) {
                error = verifyErr;
                return attachUpdatedSession(dc, {{"status", check == ShareLinkVerification::Unknown ? QStringLiteral("unknown") : QStringLiteral("failed")},
                                                 {"receipt", receipt.toJson()}, {"progress", progress}});
            }
        }
        dc.mutationStarted = true;
        if (auto cpErr = checkpoint({{"phase", QStringLiteral("revoke_intent")}, {"shareUrl", recordedUrl}})) {
            error = cpErr;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}, {"progress", progress}});
        }
        const Response rev = dc.rpc(QStringLiteral("/2/sharing/revoke_shared_link"),
                                    QJsonObject{{"url", recordedUrl}}, qMax(15000, dc.connectTimeoutMs));
        if (rev.ok() || isSharedLinkNotFound(rev)) {
            QJsonArray afterLinks;
            Error listErr;
            if (!listDirectSharedLinks(dc, locator, afterLinks, listErr)) {
                error = listErr ? listErr
                                : Error{QStringLiteral("dropbox_share_revoke_failed"),
                                        putgd::strings::storage::dropbox_worker_main::couldnt_verify_that_the_dropbox(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
            if (findLinkByUrl(afterLinks, recordedUrl).has_value()) {
                error = {QStringLiteral("dropbox_share_revoke_failed"),
                         putgd::strings::storage::dropbox_worker_main::dropbox_still_reports_the_share(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")}, {"receipt", receipt.toJson()}, {"progress", progress}});
            }
            if (!afterLinks.isEmpty()) {
                error = {QStringLiteral("dropbox_share_ambiguous"),
                         putgd::strings::storage::dropbox_worker_main::revoked_put_gds_share_link(), {}};
                return attachUpdatedSession(dc, {{"status", QStringLiteral("unknown")},
                                                 {"receipt", receipt.toJson()},
                                                 {"progress", QJsonObject{}},
                                                 {"forgetShareUrl", recordedUrl}});
            }
            receipt.directUrl.clear();
            return attachUpdatedSession(dc, {{"status", QStringLiteral("private")},
                                             {"receipt", receipt.toJson()},
                                             {"progress", QJsonObject{}},
                                             {"forgetShareUrl", recordedUrl}});
        }
        uncertain = rev.transport || rev.aborted;
        error = mapApiError(rev, QStringLiteral("dropbox_share_revoke_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_revoke_the_dropbox_share());
        return attachUpdatedSession(dc, {{"status", uncertain ? QStringLiteral("unknown") : QStringLiteral("failed")},
                                         {"receipt", receipt.toJson()}, {"progress", progress}});
    }

    error = {QStringLiteral("invalid_request"), putgd::strings::storage::dropbox_worker_main::unknown_dropbox_share_action(), {}};
    return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"receipt", receipt.toJson()}});
}

QJsonObject handleRemove(DropboxClient& dc, const QJsonObject& request, Error& error, bool& uncertain) {
    const auto receipt = StorageReceipt::fromJson(request["receipt"].toObject());
    auto progress = request["progress"].toObject();
    if (!verifySessionBinding(receipt.destination.binding, dc, error) ||
        !verifySessionBinding(receipt.objectReference, dc, error)) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"progress", progress}});
    }
    const QString locator = receiptFileId(receipt);
    const QString expectedRev = receipt.concurrencyToken;
    const QString expectedHash = receipt.objectReference["contentHash"].toString();
    if (locator.isEmpty() || expectedRev.isEmpty() || expectedHash.isEmpty()) {
        error = {QStringLiteral("unsupported_capability"),
                 putgd::strings::storage::dropbox_worker_main::upload_receipt_is_missing_the(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"progress", progress}});
    }

    const bool hadDeleteIntent = progress["phase"].toString() == QLatin1String("delete_intent");
    if (!hadDeleteIntent) {
        dc.mutationStarted = true;
        progress = QJsonObject{{"schemaVersion", 1}, {"phase", QStringLiteral("delete_intent")}, {"fileId", locator}, {"parentRev", expectedRev}};
        if (auto cpErr = checkpoint(progress)) {
            error = cpErr;
            return attachUpdatedSession(dc, {{"status", QStringLiteral("failed")}, {"progress", request["progress"].toObject()}});
        }
    }

    const Response live = dc.rpc(QStringLiteral("/2/files/get_metadata"),
                                 QJsonObject{{"path", locator}, {"include_deleted", false}},
                                 qMax(15000, dc.connectTimeoutMs));
    if (isPathNotFound(live) || (live.ok() && live.json[".tag"].toString() == QLatin1String("deleted"))) {
        return attachUpdatedSession(dc, {{"status", hadDeleteIntent ? QStringLiteral("removed") : QStringLiteral("already_missing")},
                                         {"progress", progress}});
    }
    if (!live.ok()) {
        uncertain = live.transport || live.aborted;
        error = mapApiError(live, QStringLiteral("dropbox_delete_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_verify_the_file_in_2());
        return attachUpdatedSession(dc, {{"status", uncertain ? QStringLiteral("unknown") : QStringLiteral("failed")},
                                         {"progress", progress}});
    }
    if (!liveFileMatchesReceipt(live.json, receipt)) {
        error = {QStringLiteral("remote_changed"),
                 putgd::strings::storage::dropbox_worker_main::the_file_in_dropbox_changed_2(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("changed")}, {"progress", progress}});
    }

    // True server-side atomic conditional delete via stable file ID + parent_rev.
    dc.mutationStarted = true;
    const Response del = dc.rpc(QStringLiteral("/2/files/delete_v2"),
                                QJsonObject{{"path", locator}, {"parent_rev", expectedRev}},
                                qMax(15000, dc.connectTimeoutMs));
    if (del.ok()) {
        return attachUpdatedSession(dc, {{"status", QStringLiteral("removed")}, {"progress", progress}});
    }
    if (isPathNotFound(del)) {
        return attachUpdatedSession(dc, {{"status", hadDeleteIntent ? QStringLiteral("removed") : QStringLiteral("already_missing")},
                                         {"progress", progress}});
    }
    if (isPathConflict(del)) {
        error = {QStringLiteral("remote_changed"),
                 putgd::strings::storage::dropbox_worker_main::dropbox_rejected_the_conditional_because(), {}};
        return attachUpdatedSession(dc, {{"status", QStringLiteral("changed")}, {"progress", progress}});
    }
    uncertain = del.transport || del.aborted;
    error = mapApiError(del, QStringLiteral("dropbox_delete_failed"),
                        putgd::strings::storage::dropbox_worker_main::dropbox_refused_to_the_file());
    return attachUpdatedSession(dc, {{"status", uncertain ? QStringLiteral("unknown") : QStringLiteral("failed")},
                                     {"progress", progress}});
}

QJsonObject handleTestDestination(DropboxClient& dc, const Destination& destination, Error& error) {
    const auto acct = fetchCurrentAccount(dc, error);
    if (!acct) return attachUpdatedSession(dc, {});

    const QString folderPath = destination.settings["folderPath"].toString();
    QString liveFolderName;
    if (!verifyFolder(dc, folderPath, &liveFolderName, error)) return attachUpdatedSession(dc, {});

    const bool shareEnabled = destination.settings["shareByDefault"].toBool(true);
    const QString uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString candidate = QStringLiteral("putgd-test-") + uuid + QStringLiteral(".txt");
    const QString pubId = QStringLiteral("test-") + uuid;
    const QString targetPath = joinDropboxPath(folderPath, candidate);
    const QByteArray testBytes = ("put.gd Dropbox destination test " + uuid + "\n").toUtf8();
    const QByteArray contentHashHex = computeContentHash(testBytes);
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

    OneShot uploadDev(testBytes);
    uploadDev.open(QIODevice::ReadOnly);
    const Response up = dc.contentPost(
        QStringLiteral("/2/files/upload"),
        QJsonObject{{"path", targetPath},
                    {"mode", QStringLiteral("add")},
                    {"autorename", false},
                    {"strict_conflict", true},
                    {"mute", true}},
        &uploadDev, testBytes.size(), qMax(30000, dc.connectTimeoutMs));
    if (!up.ok()) {
        error = mapApiError(up, QStringLiteral("dropbox_upload_failed"),
                            putgd::strings::storage::dropbox_worker_main::couldnt_upload_the_test_file());
        return attachUpdatedSession(dc, {{"publicReachable", false}, {"cleanupStatus", QStringLiteral("unknown")}});
    }

    const auto receipt = buildReceipt(destination, up.json, candidate, folderPath, acct->accountId,
                                      appNamespaceHash(dc.session.appKey),
                                      pubId, testBytes.size(), contentHashHex, sha256Hex, error);
    if (!receipt) {
        return attachUpdatedSession(dc, {{"publicReachable", false}, {"cleanupStatus", QStringLiteral("unknown")}});
    }
    if (auto cpErr = checkpoint({{"schemaVersion", 1}, {"phase", QStringLiteral("synthetic_uploaded")}, {"receipt", receipt->toJson()}})) {
        error = cpErr;
        return attachUpdatedSession(dc, {{"publicReachable", false}, {"cleanupStatus", QStringLiteral("unconfirmed")}});
    }

    const QString uploadedLocator = receiptFileId(*receipt);
    const QString uploadedRev = receipt->concurrencyToken;
    bool publicReachable = !shareEnabled;
    bool shareVerified = false;
    bool shareCleanupUnconfirmed = false;
    QString createdShareUrl;
    Error shareErr;

    if (shareEnabled) {
        const Response shResp = dc.rpc(
            QStringLiteral("/2/sharing/create_shared_link_with_settings"),
            QJsonObject{{"path", uploadedLocator},
                        {"settings", QJsonObject{{"requested_visibility", QStringLiteral("public")}}}});
        Error verifyErr;
        const auto createIdentity =
            shResp.ok()
                ? verifySharedLinkMatchesReceipt(dc, shResp.json, *receipt, uploadedLocator, verifyErr)
                : ShareLinkVerification::Changed;
        if (shResp.ok() && createIdentity == ShareLinkVerification::Matched &&
            isValidShareUrl(shResp.json["url"].toString()) && isPublicSharedLink(shResp.json)) {
            createdShareUrl = shResp.json["url"].toString().trimmed();
        } else if (isSharedLinkAlreadyExists(shResp)) {
            QJsonArray links;
            Error firstVerifyErr;
            if (listDirectSharedLinks(dc, uploadedLocator, links, shareErr)) {
                for (const auto& v : links) {
                    const auto o = v.toObject();
                    Error linkVerifyErr;
                    if (isValidShareUrl(o["url"].toString()) && isPublicSharedLink(o) &&
                        verifySharedLinkMatchesReceipt(dc, o, *receipt, uploadedLocator, linkVerifyErr) == ShareLinkVerification::Matched) {
                        createdShareUrl = o["url"].toString().trimmed();
                        break;
                    }
                    if (!firstVerifyErr && linkVerifyErr) firstVerifyErr = linkVerifyErr;
                }
            }
            if (createdShareUrl.isEmpty()) {
                shareCleanupUnconfirmed = true;
                if (!shareErr) {
                    shareErr = firstVerifyErr
                                   ? firstVerifyErr
                                   : Error{QStringLiteral("dropbox_share_failed"),
                                           putgd::strings::storage::dropbox_worker_main::dropbox_reported_an_existing_share(), {}};
                }
            }
        } else if (shResp.ok()) {
            const QString badUrl = shResp.json["url"].toString().trimmed();
            if (createIdentity == ShareLinkVerification::Matched && !badUrl.isEmpty()) {
                // Only revoke a non-public link after positive identity verification against our test file.
                CancelShield shield;
                const Response rev = dc.rpc(QStringLiteral("/2/sharing/revoke_shared_link"), QJsonObject{{"url", badUrl}}, 15000);
                if (!rev.ok() && !isSharedLinkNotFound(rev)) shareCleanupUnconfirmed = true;
            } else {
                shareCleanupUnconfirmed = true;
            }
            shareErr = verifyErr
                           ? verifyErr
                           : Error{QStringLiteral("dropbox_share_policy_restricted"),
                                   putgd::strings::storage::dropbox_worker_main::dropbox_didnt_create_a_share(), {}};
        } else {
            shareErr = mapApiError(shResp, QStringLiteral("dropbox_share_failed"),
                                   putgd::strings::storage::dropbox_worker_main::dropbox_refused_to_create_a_2());
        }

        if (!createdShareUrl.isEmpty()) {
            QJsonArray links;
            if (listDirectSharedLinks(dc, uploadedLocator, links, shareErr)) {
                for (const auto& v : links) {
                    const auto o = v.toObject();
                    Error linkVerifyErr;
                    if (o["url"].toString() == createdShareUrl && isPublicSharedLink(o) &&
                        verifySharedLinkMatchesReceipt(dc, o, *receipt, uploadedLocator, linkVerifyErr) == ShareLinkVerification::Matched) {
                        shareVerified = true;
                        break;
                    }
                }
            }
            if (shareVerified) {
                QNetworkAccessManager anon;
                const Response getLink = performHttp(anon, "GET", QUrl(createdShareUrl, QUrl::StrictMode), {}, nullptr, -1, 15000, {}, true);
                const QString finalPath = getLink.finalUrl.path();
                const bool redirectedToLogin = finalPath.startsWith(QLatin1String("/login")) ||
                                               finalPath.startsWith(QLatin1String("/oauth2/authorize"));
                if (getLink.ok() && !redirectedToLogin) {
                    publicReachable = true;
                } else {
                    shareErr = {QStringLiteral("dropbox_link_unreachable"),
                                putgd::strings::storage::dropbox_worker_main::the_dropbox_share_link_wasnt(),
                                {{"httpStatus", getLink.status}}};
                }
                CancelShield shield;
                if (auto cpErr = checkpoint({{"schemaVersion", 1},
                                             {"phase", QStringLiteral("synthetic_share_revoke_intent")},
                                             {"fileId", receipt->objectReference["fileId"].toString()}})) {
                    shareCleanupUnconfirmed = true;
                    if (!shareErr) shareErr = cpErr;
                } else {
                    const Response rev = dc.rpc(QStringLiteral("/2/sharing/revoke_shared_link"), QJsonObject{{"url", createdShareUrl}}, 15000);
                    if (!rev.ok() && !isSharedLinkNotFound(rev)) {
                        shareCleanupUnconfirmed = true;
                        if (!shareErr) {
                            shareErr = mapApiError(rev, QStringLiteral("dropbox_share_revoke_failed"),
                                                   putgd::strings::storage::dropbox_worker_main::couldnt_confirm_revoking_the_test());
                        }
                    }
                }
            } else {
                shareCleanupUnconfirmed = true;
                if (!shareErr) {
                    shareErr = {QStringLiteral("dropbox_share_failed"),
                                putgd::strings::storage::dropbox_worker_main::couldnt_verify_the_share_link(), {}};
                }
            }
        }
    }

    // Conditionally delete the synthetic test file using stable file ID + atomic parent_rev.
    QString cleanupStatus = QStringLiteral("unconfirmed");
    Error cleanupErr;
    {
        CancelShield shield;
        if (auto cpErr = checkpoint({{"schemaVersion", 1},
                                     {"phase", QStringLiteral("synthetic_cleanup_intent")},
                                     {"target", receipt->toJson()}})) {
            cleanupErr = cpErr;
        } else {
            const Response del = dc.rpc(QStringLiteral("/2/files/delete_v2"),
                                        QJsonObject{{"path", uploadedLocator}, {"parent_rev", uploadedRev}}, 15000);
            if (del.ok()) {
                cleanupStatus = QStringLiteral("removed");
            } else if (isPathNotFound(del)) {
                cleanupStatus = QStringLiteral("missing");
            } else {
                cleanupErr = mapApiError(del, QStringLiteral("dropbox_cleanup_failed"),
                                         putgd::strings::storage::dropbox_worker_main::couldnt_the_synthetic_test_file());
            }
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

    if (shareErr) error = shareErr;
    else if (cleanupErr) error = cleanupErr;

    QJsonObject testOut{
        {"accountId", acct->accountId},
        {"accountName", acct->accountName},
        {"folderPath", folderPath},
        {"folderName", liveFolderName},
        {"shareTested", shareEnabled},
        {"shareVerified", shareVerified},
        {"publicReachable", publicReachable},
        {"cleanupStatus", cleanupStatus}};
    if (shareCleanupUnconfirmed) testOut["shareCleanupStatus"] = QStringLiteral("unconfirmed");
    return attachUpdatedSession(dc, testOut);
}

QJsonObject dispatch(QNetworkAccessManager& nam, QJsonObject& request, Error& error, bool& uncertain) {
    cancelShielded = false;
    const QString method = request["method"].toString();
    if (method == QLatin1String("signIn")) return handleSignIn(request, error, uncertain);
    if (method == QLatin1String("refreshToken")) return handleRefreshToken(request, error);
    if (method == QLatin1String("signOut")) return handleSignOut(request, error);

    DropboxClient dc(nam);
    Destination destination;
    if (!initDropboxClient(request, dc, destination, error)) return {};
    struct Wipe { DropboxClient& d; ~Wipe() { cleanse(d.appKey); cleanseSession(d.session); } } wipe{dc};

    if (method == QLatin1String("inspectAccount")) return handleInspectAccount(dc, destination, error);
    if (method == QLatin1String("createFolder")) return handleCreateFolder(dc, request, error);
    if (method == QLatin1String("checkName")) return handleCheckName(dc, destination, request, error);
    if (method == QLatin1String("upload")) return handleUpload(dc, destination, request, error, uncertain);
    if (method == QLatin1String("stat")) return handleStat(dc, request, error);
    if (method == QLatin1String("reconcile")) return handleReconcile(dc, destination, request, error);
    if (method == QLatin1String("share")) return handleShare(dc, request, error, uncertain);
    if (method == QLatin1String("remove")) return handleRemove(dc, request, error, uncertain);
    if (method == QLatin1String("testDestination")) return handleTestDestination(dc, destination, error);

    error = {QStringLiteral("dropbox_protocol"), putgd::strings::storage::dropbox_worker_main::unknown_dropbox_helper_method(), {}};
    return {};
}
}
}

int main(int argc, char** argv) {
    return putgd::dropbox::stdio.runSession(argc, argv, "putgd-dropbox-worker", putgd::buildManifestJson(),
                                            putgd::useHostCaBundle, [](const putgd::worker::Stdio::Serve& serve) {
                                                QNetworkAccessManager nam;
                                                nam.setCookieJar(new putgd::dropbox::NoCookies);
                                                serve([&](QJsonObject& request, putgd::Error& error, bool& uncertain) {
                                                    return putgd::dropbox::dispatch(nam, request, error, uncertain);
                                                });
                                            });
}
