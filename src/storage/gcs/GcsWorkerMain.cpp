#include "core/Recovery.h"
// putgd-gcs-worker: one Google Cloud Storage JSON API v1 request per process (#2339).
//
// The resident writes one request line on stdin: {schemaVersion:1, method, destination,
// credentials:{serviceAccountJson}, policy:{...}, ...}. Credentials arrive only there,
// never in argv or the environment, and are wiped on exit and never echoed.
#include "GcsCommon.h"
#include "GcsCrypto.h"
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
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <openssl/crypto.h>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <atomic>
#include <cstring>
#include <memory>
#include <optional>
#include "putgd/strings/storage.h"

namespace putgd::gcs {
namespace {
constexpr qint64 maximumLine = 256 * 1024;
worker::Stdio stdio{maximumLine, QStringLiteral("gcs")};
auto& cancelled = stdio.cancelled;
bool cancelShielded = false;
bool isCancelled() { return !cancelShielded && cancelled.load(); }

// Temporarily shields cleanup/abort requests from cancelling without ever clearing stdio.cancelled,
// so cancellation arriving before or during cleanup is always preserved for the caller.
struct CancelShield {
    bool previous;
    CancelShield() : previous(cancelShielded) { cancelShielded = true; }
    ~CancelShield() { cancelShielded = previous; }
};

Error checkpoint(const QJsonObject& journal) { return stdio.checkpoint(journal); }
Error stoppedError() {
    return {QStringLiteral("cancelled"),
            putgd::strings::storage::gcs_worker_main::cancelled_requests_already_sent_to(), {}};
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
    QByteArray md5Base64;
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
        if (cancelled.load()) return std::nullopt;
    }
    out.md5Base64 = md5.result().toBase64();
    out.sha256Hex = sha256.result().toHex();
    return out;
}

QString trimmedApiUrl(const QJsonObject& settings) {
    return canonicalApiUrl(settings);
}

bool validUploadUri(const QString& uri, const QJsonObject& settings) {
    const QUrl url(uri, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment()) return false;
    const QUrl api(trimmedApiUrl(settings), QUrl::StrictMode);
    if (url.scheme() == QLatin1String("https")) {
        return api.scheme() == QLatin1String("https") &&
               url.host().compare(QLatin1String("storage.googleapis.com"), Qt::CaseInsensitive) == 0 &&
               (url.port() == -1 || url.port() == 443) &&
               url.path().startsWith(QLatin1String("/upload/storage/v1/"));
    }
    return isLoopbackUrl(api.toString()) && url.scheme() == QLatin1String("http") &&
           url.host().compare(api.host(), Qt::CaseInsensitive) == 0 && url.port(80) == api.port(80) &&
           url.path().startsWith(QLatin1String("/upload/storage/v1/"));
}

QString scrubbedUrl(const QString& urlText) {
    QUrl url(urlText, QUrl::StrictMode);
    url.setQuery(QString());
    url.setFragment(QString());
    return url.toString(QUrl::FullyEncoded);
}

std::optional<qint64> parseRangeEnd(const QString& rangeHeader) {
    static const QRegularExpression re(QStringLiteral("^bytes=0-(\\d+)$"));
    const auto m = re.match(rangeHeader.trimmed());
    if (!m.hasMatch()) return std::nullopt;
    bool ok = false;
    const qint64 end = m.captured(1).toLongLong(&ok);
    return ok && end >= 0 ? std::optional<qint64>(end) : std::nullopt;
}

enum class RangeParseStatus { Empty, Valid, Malformed, OutOfRange };

RangeParseStatus parseConfirmedOffset(const QString& rangeHeader, qint64 maxConfirmed, qint64& outOffset) {
    if (rangeHeader.trimmed().isEmpty()) {
        outOffset = 0;
        return RangeParseStatus::Empty;
    }
    const auto end = parseRangeEnd(rangeHeader);
    if (!end) return RangeParseStatus::Malformed;
    // Validate against maxConfirmed before incrementing so *end + 1 can never overflow signed qint64.
    if (*end < 0 || *end >= maxConfirmed) return RangeParseStatus::OutOfRange;
    outOffset = *end + 1;
    return RangeParseStatus::Valid;
}

class NoCookies final : public QNetworkCookieJar {
public:
    bool setCookiesFromUrl(const QList<QNetworkCookie>&, const QUrl&) override { return false; }
};

struct SessionTokenCache {
    QByteArray accountDigest;
    QString tokenUri;
    QString accessToken;
    QDateTime expiresAt;
    ~SessionTokenCache() { clear(); }
    void clear() {
        if (!accessToken.isEmpty()) {
            OPENSSL_cleanse(accessToken.data(), size_t(accessToken.size()) * sizeof(QChar));
            accessToken.clear();
        }
        accountDigest.clear();
        tokenUri.clear();
        expiresAt = {};
    }
    static QByteArray digestFor(const ServiceAccount& account) {
        QCryptographicHash hash(QCryptographicHash::Sha256);
        hash.addData(account.clientEmail.toUtf8());
        hash.addData(QByteArrayView("\0", 1));
        hash.addData(account.privateKeyPem.toUtf8());
        hash.addData(QByteArrayView("\0", 1));
        hash.addData(account.tokenUri.toUtf8());
        return hash.result();
    }
};

class Client {
public:
    Client(QNetworkAccessManager& nam, QJsonObject settings, ServiceAccount account, SessionTokenCache* tokenCache = nullptr)
        : settings_(std::move(settings)), account_(std::move(account)), nam_(nam), tokenCache_(tokenCache) {
        if (tokenCache_) {
            accountDigest_ = SessionTokenCache::digestFor(account_);
            const auto now = QDateTime::currentDateTimeUtc();
            if (tokenCache_->accountDigest == accountDigest_ &&
                tokenCache_->tokenUri == account_.tokenUri &&
                !tokenCache_->accessToken.isEmpty() &&
                tokenCache_->expiresAt.isValid() &&
                now.secsTo(tokenCache_->expiresAt) > 60) {
                accessToken_ = tokenCache_->accessToken;
                tokenExpiresAt_ = tokenCache_->expiresAt;
            } else {
                tokenCache_->clear();
            }
        }
    }
    ~Client() {
        if (!account_.privateKeyPem.isEmpty())
            OPENSSL_cleanse(account_.privateKeyPem.data(), size_t(account_.privateKeyPem.size()) * sizeof(QChar));
        if (!account_.clientEmail.isEmpty())
            OPENSSL_cleanse(account_.clientEmail.data(), size_t(account_.clientEmail.size()) * sizeof(QChar));
        if (!accessToken_.isEmpty())
            OPENSSL_cleanse(accessToken_.data(), size_t(accessToken_.size()) * sizeof(QChar));
        account_.privateKeyPem.clear();
        account_.clientEmail.clear();
        accessToken_.clear();
    }

    const ServiceAccount& account() const { return account_; }
    const QJsonObject& settings() const { return settings_; }

    Response send(const QByteArray& verb, const QUrl& url, const QList<QPair<QByteArray, QByteArray>>& headers,
                  const QByteArray& body = {}, QIODevice* device = nullptr,
                  const std::function<void(qint64)>& sentBytes = {}, bool isFileData = false,
                  bool followRedirects = false) {
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             followRedirects ? QNetworkRequest::NoLessSafeRedirectPolicy : QNetworkRequest::ManualRedirectPolicy);
        for (const auto& [name, value] : headers) request.setRawHeader(name, value);
        const int deadline = settings_.value("requestTimeoutMs").toInt(600000);
        request.setTransferTimeout(qMax(settings_.value("connectTimeoutMs").toInt(10000), 30000));
        QNetworkReply* reply = nullptr;
        std::unique_ptr<OneShot> owned;
        if (verb == "GET") {
            reply = nam_.get(request);
        } else if (verb == "DELETE" && !device && body.isEmpty()) {
            reply = nam_.deleteResource(request);
        } else {
            if (!device) {
                owned = std::make_unique<OneShot>(body);
                owned->open(QIODevice::ReadOnly);
                device = owned.get();
                request.setHeader(QNetworkRequest::ContentLengthHeader, body.size());
            }
            request.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
            reply = nam_.sendCustomRequest(request, verb, device);
        }
        QEventLoop loop;
        Response out;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        if (sentBytes) QObject::connect(reply, &QNetworkReply::uploadProgress, &loop, [&sentBytes](qint64 sent, qint64) { sentBytes(sent); });
        QTimer poll;
        poll.setInterval(50);
        QElapsedTimer clock;
        clock.start();
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (isCancelled() || (!isFileData && clock.elapsed() > deadline)) { out.aborted = true; reply->abort(); }
        });
        poll.start();
        if (!reply->isFinished()) loop.exec();
        poll.stop();
        out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        out.location = QString::fromUtf8(reply->rawHeader("Location"));
        out.range = QString::fromUtf8(reply->rawHeader("Range"));
        out.body = reply->readAll().left(4 * 1024 * 1024);
        out.json = QJsonDocument::fromJson(out.body).object();
        if (out.status == 0) {
            out.transport = true;
            const bool timedOut = !out.aborted &&
                                  (reply->error() == QNetworkReply::OperationCanceledError || reply->error() == QNetworkReply::TimeoutError);
            out.detail = out.aborted ? (isCancelled() ? putgd::strings::storage::transport::cancelled() : putgd::strings::storage::transport::deadline())
                       : timedOut ? putgd::strings::storage::transport::the_transfer_timed_out()
                                  : putgd::strings::storage::transport::network_error_error(int(reply->error()));
        }
        reply->deleteLater();
        return out;
    }

    // Fresh unauthenticated client used by Test upload and link so signed/unsigned link checks
    // never share connections, cookies or auth state with the GCS API client.
    Response sendAnonymousGet(const QUrl& url, bool followRedirects) {
        QNetworkAccessManager anon;
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             followRedirects ? QNetworkRequest::NoLessSafeRedirectPolicy : QNetworkRequest::ManualRedirectPolicy);
        const int deadline = settings_.value("requestTimeoutMs").toInt(600000);
        request.setTransferTimeout(qMax(settings_.value("connectTimeoutMs").toInt(10000), 30000));
        QNetworkReply* reply = anon.get(request);
        QEventLoop loop;
        Response out;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QTimer poll;
        poll.setInterval(50);
        QElapsedTimer clock;
        clock.start();
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (cancelled.load() || clock.elapsed() > deadline) { out.aborted = true; reply->abort(); }
        });
        poll.start();
        if (!reply->isFinished()) loop.exec();
        poll.stop();
        out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        out.location = QString::fromUtf8(reply->rawHeader("Location"));
        out.body = reply->readAll().left(4 * 1024 * 1024);
        if (out.status == 0) {
            out.transport = true;
            out.detail = out.aborted ? (cancelled.load() ? putgd::strings::storage::transport::cancelled() : putgd::strings::storage::transport::deadline())
                                     : putgd::strings::storage::transport::network_error_error(int(reply->error()));
        }
        reply->deleteLater();
        return out;
    }

    Error ensureToken(bool forceRefresh = false) {
        const auto now = QDateTime::currentDateTimeUtc();
        if (!forceRefresh && !accessToken_.isEmpty() && tokenExpiresAt_.isValid() && now.secsTo(tokenExpiresAt_) > 60)
            return {};
        Error signError;
        const QByteArray jwt = createOAuthJwt(account_, QStringLiteral("https://www.googleapis.com/auth/devstorage.read_write"),
                                              now.toSecsSinceEpoch(), 3600, &signError);
        if (jwt.isEmpty()) return signError;
        const QByteArray form = "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Ajwt-bearer&assertion=" + jwt;
        Response r;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (attempt) QThread::msleep(400 * attempt);
            if (isCancelled()) return stoppedError();
            r = send("POST", QUrl(account_.tokenUri, QUrl::StrictMode),
                     {{"Content-Type", "application/x-www-form-urlencoded"}}, form);
            if (r.aborted || r.ok() || !(r.transport || r.status == 429 || r.status >= 500)) break;
        }
        if (!r.ok()) {
            if (tokenCache_) tokenCache_->clear();
            return failure(r, QStringLiteral("authorize"));
        }
        const QString token = r.json["access_token"].toString();
        const qint64 expiresIn = qMax<qint64>(60, qint64(r.json["expires_in"].toDouble(3600)));
        if (token.isEmpty()) {
            if (tokenCache_) tokenCache_->clear();
            return {QStringLiteral("gcs_protocol"),
                    putgd::strings::storage::gcs_worker_main::google_oauth2_returned_an_incomplete(),
                    {{"requestStage", QStringLiteral("authorize")}}};
        }
        if (!accessToken_.isEmpty())
            OPENSSL_cleanse(accessToken_.data(), size_t(accessToken_.size()) * sizeof(QChar));
        accessToken_ = token;
        tokenExpiresAt_ = QDateTime::currentDateTimeUtc().addSecs(expiresIn);
        if (tokenCache_) {
            tokenCache_->clear();
            tokenCache_->accountDigest = accountDigest_;
            tokenCache_->tokenUri = account_.tokenUri;
            tokenCache_->accessToken = accessToken_;
            tokenCache_->expiresAt = tokenExpiresAt_;
        }
        return {};
    }

    Response apiCall(const QByteArray& verb, const QUrl& url, const QList<QPair<QByteArray, QByteArray>>& extraHeaders,
                     const QByteArray& body, bool idempotent, QIODevice* device = nullptr,
                     const std::function<void(qint64)>& sentBytes = {}, bool isFileData = false) {
        Response out;
        for (int attempt = 0; attempt < (idempotent ? 3 : 1); ++attempt) {
            if (attempt) QThread::msleep(400 * attempt);
            if (auto e = ensureToken(); e) {
                out.status = 401;
                out.json = QJsonObject{{"error", e.code}};
                return out;
            }
            auto headers = extraHeaders;
            headers.prepend({"Authorization", "Bearer " + accessToken_.toUtf8()});
            out = send(verb, url, headers, body, device, sentBytes, isFileData);
            if (out.aborted || out.ok()) return out;
            if (out.status == 401 && !device && !ensureToken(true)) {
                headers = extraHeaders;
                headers.prepend({"Authorization", "Bearer " + accessToken_.toUtf8()});
                out = send(verb, url, headers, body, nullptr, sentBytes, isFileData);
                if (out.aborted || out.ok()) return out;
            }
            if (!(out.transport || out.status == 429 || out.status >= 500)) return out;
        }
        return out;
    }

    static Error failure(const Response& r, const QString& stage) {
        static const QStringList known{
            QStringLiteral("invalid_grant"), QStringLiteral("invalid_client"), QStringLiteral("unauthorized_client"),
            QStringLiteral("authError"), QStringLiteral("forbidden"), QStringLiteral("notFound"),
            QStringLiteral("conditionNotMet"), QStringLiteral("rateLimitExceeded"), QStringLiteral("userRateLimitExceeded"),
            QStringLiteral("backendError"), QStringLiteral("internalError"), QStringLiteral("invalid"),
            QStringLiteral("required"), QStringLiteral("quotaExceeded")};
        const auto reason = r.reason();
        QJsonObject details{{"requestStage", stage},
                            {"httpStatus", r.status},
                            {"serviceCode", known.contains(reason) ? reason : QStringLiteral("unclassified")}};
        if (r.aborted && isCancelled()) return {QStringLiteral("cancelled"), stoppedError().message, details};
        if (r.transport) {
            details["transport"] = r.detail;
            return {QStringLiteral("gcs_transport_unknown"),
                    putgd::strings::storage::gcs_worker_main::unreachable(r.detail),
                    details};
        }
        if (stage == QLatin1String("authorize") && (r.status == 400 || r.status == 401))
            return {QStringLiteral("gcs_authentication_failed"),
                    putgd::strings::storage::gcs_worker_main::google_rejected_the_service_account(),
                    details};
        if (r.status == 401)
            return {QStringLiteral("gcs_authentication_failed"),
                    putgd::strings::storage::gcs_worker_main::google_cloud_storage_rejected_the(),
                    details};
        if (r.status == 403)
            return {QStringLiteral("gcs_permission_denied"),
                    putgd::strings::storage::gcs_worker_main::permission_missing(stage),
                    details};
        if (r.status == 404 && (stage == QLatin1String("bucket") || stage == QLatin1String("upload") || stage == QLatin1String("resumable_start")))
            return {QStringLiteral("gcs_bucket_not_found"),
                    putgd::strings::storage::gcs_worker_main::google_cloud_storage_couldnt_find(),
                    details};
        if (r.status == 412)
            return {QStringLiteral("precondition_changed"),
                    putgd::strings::storage::gcs_worker_main::the_object_in_google_cloud(),
                    details};
        if (r.status == 429)
            return {QStringLiteral("gcs_rate_limited"),
                    putgd::strings::storage::gcs_worker_main::google_cloud_storage_is_limiting(),
                    details};
        if (r.status >= 500)
            return {QStringLiteral("gcs_service_unavailable"),
                    putgd::strings::storage::gcs_worker_main::google_cloud_storage_returned_a(),
                    details};
        return {QStringLiteral("gcs_request_failed"),
                known.contains(reason) ? putgd::strings::storage::gcs_worker_main::refused_code(r.status, reason)
                                       : putgd::strings::storage::gcs_worker_main::refused_unclassified(r.status),
                details};
    }

private:
    QJsonObject settings_;
    ServiceAccount account_;
    QString accessToken_;
    QDateTime tokenExpiresAt_;
    QNetworkAccessManager& nam_;
    SessionTokenCache* tokenCache_ = nullptr;
    QByteArray accountDigest_;
};

class Worker {
public:
    Worker(QNetworkAccessManager& nam, const QJsonObject& request, ServiceAccount account, SessionTokenCache* tokenCache = nullptr)
        : request_(request),
          destination_(Destination::fromJson(request["destination"].toObject())),
          policy_{qint64(request["policy"].toObject()["resumableThresholdBytes"].toDouble(double(UploadPolicy{}.resumableThresholdBytes))),
                  qint64(request["policy"].toObject()["chunkBytes"].toDouble(double(UploadPolicy{}.chunkBytes)))},
          client_(nam, destination_.settings, std::move(account), tokenCache) {
        request_.remove("credentials");
    }

    QJsonObject run(Error& error, bool& uncertain) {
        const auto method = request_["method"].toString();
        if (auto e = validateSettings(destination_.settings)) { error = e; return {}; }
        if (destination_.providerId != providerId) {
            error = {QStringLiteral("gcs_protocol"), putgd::strings::storage::gcs_worker_main::request_is_not_a_google(), {}};
            return {};
        }
        if (auto e = client_.ensureToken()) { error = e; return {}; }
        if (method == QLatin1String("checkName")) return checkName(error);
        if (method == QLatin1String("upload")) return upload(error, uncertain);
        if (method == QLatin1String("reconcile")) return reconcile(error);
        if (method == QLatin1String("stat")) return stat(error);
        if (method == QLatin1String("refreshLink")) return refreshLink(error);
        if (method == QLatin1String("remove")) return remove(error, uncertain);
        if (method == QLatin1String("abandon")) return abandon(error);
        if (method == QLatin1String("testDestination")) return testDestination(error);
        error = {QStringLiteral("gcs_protocol"), putgd::strings::storage::gcs_worker_main::unsupported_worker_method(), {}};
        return {};
    }

private:
    QJsonObject request_;
    Destination destination_;
    UploadPolicy policy_;
    bool synthetic_ = false;
    Client client_;

    QJsonObject settings() const { return destination_.settings; }
    QString bucket() const { return settings()["bucket"].toString(); }
    void progress(const QString& phase, qint64 sent, qint64 total) { stdio.progress(phase, sent, total); }

    QUrl objectMetadataUrl(const QString& key, const QString& query = {}) const {
        QString url = trimmedApiUrl(settings()) + QStringLiteral("/storage/v1/b/") +
                      rfc3986Encode(bucket()) + QStringLiteral("/o/") + rfc3986Encode(key);
        if (!query.isEmpty()) url += QLatin1Char('?') + query;
        return QUrl(url, QUrl::StrictMode);
    }

    QUrl uploadEndpointUrl(const QString& query) const {
        return QUrl(trimmedApiUrl(settings()) + QStringLiteral("/upload/storage/v1/b/") +
                    rfc3986Encode(bucket()) + QStringLiteral("/o?") + query, QUrl::StrictMode);
    }

    QString buildPreconditionQuery(const QString& condition, const QJsonObject& reference, const QString& concurrencyToken, Error& error) const {
        if (condition == QLatin1String("absent")) return QStringLiteral("ifGenerationMatch=0");
        if (condition == QLatin1String("match")) {
            const auto gen = reference["generation"].toString(concurrencyToken);
            if (gen.isEmpty()) {
                error = {QStringLiteral("gcs_protocol"), putgd::strings::storage::gcs_worker_main::missing_expected_generation_conditional_replace(), {}};
                return {};
            }
            QString q = QStringLiteral("ifGenerationMatch=") + rfc3986Encode(gen);
            const auto metagen = reference["metageneration"].toString();
            if (!metagen.isEmpty()) q += QStringLiteral("&ifMetagenerationMatch=") + rfc3986Encode(metagen);
            return q;
        }
        error = {QStringLiteral("unsupported_capability"), putgd::strings::storage::gcs::unsupported_upload_precondition_google_cloud(), {}};
        return {};
    }

    QJsonObject buildObjectMetadata(const QString& key, const Artifact& artifact, const QString& publication) const {
        QJsonObject meta{
            {"name", key},
            {"contentType", artifact.mime.isEmpty() ? QStringLiteral("application/octet-stream") : artifact.mime},
            {"metadata", QJsonObject{
                {"putgd-publication-id", publication},
                {"putgd-sha256", artifact.sha256},
            }},
        };
        const auto sc = settings()["storageClass"].toString(QStringLiteral("DEFAULT"));
        if (!sc.isEmpty() && sc != QLatin1String("DEFAULT")) meta["storageClass"] = sc;
        return meta;
    }

    QString generateLink(const QString& key, QString& expiresAt, Error& error) const {
        if (settings()["linkMode"].toString() != QLatin1String("signed")) return publicUrl(settings(), key);
        const qint64 seconds = qBound<qint64>(1, qint64(settings()["linkValidityDays"].toInt(maximumLinkDays)) * 86400LL, maximumSignedUrlSeconds);
        V4SignRequest signReq;
        signReq.apiUrl = trimmedApiUrl(settings());
        signReq.bucket = bucket();
        signReq.objectName = key;
        signReq.clientEmail = client_.account().clientEmail;
        signReq.privateKeyPem = client_.account().privateKeyPem;
        signReq.timestampUtc = QDateTime::currentDateTimeUtc();
        signReq.expiresSeconds = seconds;
        const auto signedParts = signV4Url(signReq, &error);
        if (!signedParts) return {};
        expiresAt = signedParts->expiresAtUtc.toString(Qt::ISODateWithMs);
        return signedParts->signedUrl;
    }

    std::optional<StorageReceipt> buildReceipt(const QString& key, const QJsonObject& gcsObj, const QString& publication,
                                               const QString& sha256, qint64 expectedBytes, const QByteArray& expectedMd5Base64,
                                               Error& error) const {
        const auto generation = gcsObj["generation"].toString();
        const auto metageneration = gcsObj["metageneration"].toString();
        const auto returnedName = gcsObj["name"].toString();
        if (generation.isEmpty() || metageneration.isEmpty() || returnedName != key) {
            error = recoveryError(QStringLiteral("gcs_upload_unconfirmed"), putgd::strings::storage::gcs_worker_main::google_cloud_storage_accepted_the(), strings::storage::recovery::check_before_resending(), {{"requestStage", QStringLiteral("verify")}});
            return std::nullopt;
        }
        bool sizeOk = false;
        const qint64 returnedSize = gcsObj["size"].toString().toLongLong(&sizeOk);
        if (!sizeOk || returnedSize != expectedBytes) {
            error = {QStringLiteral("gcs_upload_unconfirmed"),
                     putgd::strings::storage::gcs_worker_main::google_cloud_storage_reported_a(),
                     {{"requestStage", QStringLiteral("verify")}}};
            return std::nullopt;
        }
        const auto md5Hash = gcsObj["md5Hash"].toString();
        if (!expectedMd5Base64.isEmpty() && !md5Hash.isEmpty() && md5Hash.toLatin1() != expectedMd5Base64) {
            error = {QStringLiteral("gcs_upload_unconfirmed"),
                     putgd::strings::storage::gcs_worker_main::google_cloud_storage_reported_a_2(),
                     {{"requestStage", QStringLiteral("verify")}}};
            return std::nullopt;
        }
        StorageReceipt out;
        out.destination = destination_;
        QString expiresAt;
        out.directUrl = generateLink(key, expiresAt, error);
        if (error) return std::nullopt;
        QJsonObject ref{
            {"schemaVersion", 1},
            {"bucket", bucket()},
            {"key", key},
            {"generation", generation},
            {"metageneration", metageneration},
            {"etag", gcsObj["etag"].toString()},
            {"sha256", sha256},
            {"bytes", double(expectedBytes)},
        };
        if (!gcsObj["crc32c"].toString().isEmpty()) ref["crc32c"] = gcsObj["crc32c"].toString();
        if (!md5Hash.isEmpty()) ref["md5Hash"] = md5Hash;
        if (!expiresAt.isEmpty()) ref["linkExpiresAt"] = expiresAt;
        out.objectReference = ref;
        out.concurrencyToken = generation;
        out.publicationId = publication;
        return out;
    }

    QJsonObject result(const QString& status, const StorageReceipt& r) const {
        return {{"status", status}, {"receipt", r.toJson()}};
    }

    QJsonObject checkName(Error& error) {
        const auto key = objectName(settings(), request_["candidate"].toString());
        if (!validObjectName(key)) {
            error = {QStringLiteral("gcs_name_invalid"),
                     putgd::strings::storage::gcs_worker_main::the_file_name_is_invalid(), {}};
            return {{"status", QStringLiteral("inconclusive")}};
        }
        const auto r = client_.apiCall("GET", objectMetadataUrl(key), {}, {}, true);
        if (r.status == 404) {
            // Distinguish missing object from missing bucket if GCS message indicates bucket missing.
            const auto msg = r.json["error"].toObject()["message"].toString();
            if (msg.contains(QLatin1String("bucket does not exist"), Qt::CaseInsensitive)) {
                error = Client::failure(r, QStringLiteral("bucket"));
                return {{"status", QStringLiteral("inconclusive")}};
            }
            return {{"status", QStringLiteral("absent")},
                    {"objectReference", QJsonObject{{"schemaVersion", 1}, {"bucket", bucket()}, {"key", key}}},
                    {"concurrencyToken", QString()}};
        }
        if (r.ok()) {
            const auto gen = r.json["generation"].toString();
            QJsonObject ref{{"schemaVersion", 1}, {"bucket", bucket()}, {"key", key},
                            {"generation", gen}, {"metageneration", r.json["metageneration"].toString()},
                            {"etag", r.json["etag"].toString()}};
            return {{"status", QStringLiteral("present")}, {"objectReference", ref}, {"concurrencyToken", gen}};
        }
        error = Client::failure(r, QStringLiteral("check_name"));
        return {{"status", QStringLiteral("inconclusive")}};
    }

    std::optional<QJsonObject> fetchLiveObject(const QString& key, Error& error, const QString& generation = {}) {
        const QString query = generation.isEmpty() ? QString() : QStringLiteral("generation=") + rfc3986Encode(generation);
        const auto r = client_.apiCall("GET", objectMetadataUrl(key, query), {}, {}, true);
        if (r.status == 404) { error = {}; return QJsonObject{}; }
        if (!r.ok()) { error = Client::failure(r, QStringLiteral("stat")); return std::nullopt; }
        return r.json;
    }

    bool matchesPublication(const QJsonObject& obj, const QString& publication, const QString& sha256, qint64 bytes) const {
        if (obj.isEmpty() || publication.isEmpty() || sha256.isEmpty() || bytes < 0) return false;
        const auto meta = obj["metadata"].toObject();
        if (meta["putgd-publication-id"].toString() != publication) return false;
        if (meta["putgd-sha256"].toString() != sha256) return false;
        bool sizeOk = false;
        const qint64 sz = obj["size"].toString().toLongLong(&sizeOk);
        return sizeOk && sz == bytes;
    }

    Error abortResumableSession(const QString& uploadUri) {
        if (uploadUri.isEmpty()) return {};
        if (!validUploadUri(uploadUri, settings())) {
            return {QStringLiteral("gcs_journal_invalid"),
                    putgd::strings::storage::gcs_worker_main::the_saved_resumable_upload_uri(), {}};
        }
        CancelShield shield;
        const auto r = client_.apiCall("DELETE", QUrl(uploadUri, QUrl::StrictMode), {{"Content-Length", "0"}}, {}, true);
        // GCS returns HTTP 499 (Client Closed Request) when a resumable upload is successfully cancelled.
        if (r.status == 499 || r.ok() || r.status == 404 || r.status == 410) return {};
        return Client::failure(r, QStringLiteral("resumable_abort"));
    }

    QJsonObject upload(Error& error, bool& uncertain) {
        const auto artifact = Artifact::fromJson(request_["artifact"].toObject());
        const auto publication = request_["publicationId"].toString();
        const auto condition = request_["condition"].toString();
        const auto reference = request_["objectReference"].toObject();
        const auto concurrencyToken = request_["concurrencyToken"].toString();
        const auto key = objectName(settings(), request_["candidate"].toString());
        if (!validObjectName(key)) {
            error = {QStringLiteral("gcs_name_invalid"),
                     putgd::strings::storage::gcs_worker_main::the_file_name_is_invalid_2(), {}};
            return {};
        }
        const auto precondition = buildPreconditionQuery(condition, reference, concurrencyToken, error);
        if (error) return {};

        progress(QStringLiteral("preparing"), 0, artifact.bytes);
        const auto whole = hashFile(artifact.path);
        if (!whole) {
            error = cancelled.load() ? stoppedError()
                                     : Error{QStringLiteral("artifact_invalid"),
                                             putgd::strings::storage::common::the_temporary_file_upload_is(), {}};
            return {};
        }
        if (whole->bytes != artifact.bytes || QString::fromLatin1(whole->sha256Hex) != artifact.sha256) {
            error = {QStringLiteral("artifact_changed"),
                     putgd::strings::storage::common::the_temporary_file_changed_before(), {}};
            return {};
        }

        const bool useResumable = artifact.bytes > policy_.resumableThresholdBytes ||
                                  !request_["resume"].toObject()["uploadId"].toString().isEmpty();
        QJsonObject gcsObj;
        bool collision = false;
        if (useResumable) {
            gcsObj = uploadResumable(artifact, key, publication, whole->md5Base64, precondition, error, uncertain, collision);
        } else {
            gcsObj = uploadMultipart(artifact, key, publication, precondition, error, uncertain, collision);
        }
        if (collision) return {{"status", QStringLiteral("collision")}};
        if (gcsObj.isEmpty()) return uncertain ? QJsonObject{{"status", QStringLiteral("unknown")}} : QJsonObject{};

        progress(QStringLiteral("finalizing"), artifact.bytes, artifact.bytes);
        const auto built = buildReceipt(key, gcsObj, publication, artifact.sha256, artifact.bytes, whole->md5Base64, error);
        if (!built) {
            uncertain = true;
            return {{"status", QStringLiteral("unknown")}};
        }
        return result(QStringLiteral("uploaded"), *built);
    }

    QJsonObject uploadMultipart(const Artifact& artifact, const QString& key, const QString& publication,
                                const QString& precondition, Error& error, bool& uncertain, bool& collision) {
        const QByteArray metaBytes = QJsonDocument(buildObjectMetadata(key, artifact, publication)).toJson(QJsonDocument::Compact);
        const QByteArray mime = artifact.mime.isEmpty() ? QByteArray("application/octet-stream") : artifact.mime.toUtf8();
        const QUrl url = uploadEndpointUrl(QStringLiteral("uploadType=multipart&") + precondition);

        for (int attempt = 0; attempt < 3; ++attempt) {
            error = {};
            if (attempt) QThread::msleep(400 * attempt);
            if (cancelled.load()) { error = stoppedError(); return {}; }
            if (auto e = client_.ensureToken(); e) { error = e; return {}; }

            const QByteArray boundary = "putgd_" + QUuid::createUuid().toString(QUuid::Id128).toLatin1();
            const QByteArray prefix = "--" + boundary + "\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n" +
                                      metaBytes + "\r\n--" + boundary + "\r\nContent-Type: " + mime + "\r\n\r\n";
            const QByteArray suffix = "\r\n--" + boundary + "--\r\n";
            MultipartOneShot body(prefix, artifact.path, artifact.bytes, suffix);
            if (!body.open(QIODevice::ReadOnly)) {
                error = {QStringLiteral("artifact_invalid"),
                         putgd::strings::storage::common::couldnt_read_the_temporary_upload(), {}};
                return {};
            }
            const QList<QPair<QByteArray, QByteArray>> headers{
                {"Content-Type", "multipart/related; boundary=" + boundary},
                {"Content-Length", QByteArray::number(body.size())},
            };
            const auto r = client_.apiCall("POST", url, headers, {}, false, &body,
                                           [&](qint64 sent) { progress(QStringLiteral("uploading"), qMin(sent, artifact.bytes), artifact.bytes); },
                                           true);
            if (r.ok()) {
                if (r.json["generation"].toString().isEmpty()) {
                    error = recoveryError(QStringLiteral("gcs_upload_unconfirmed"), putgd::strings::storage::gcs_worker_main::google_cloud_storage_accepted_the_2(), strings::storage::recovery::check_before_resending(), {{"requestStage", QStringLiteral("upload")}});
                    uncertain = true;
                    return {};
                }
                return r.json;
            }
            if (r.status == 412) {
                collision = true;
                error = {QStringLiteral("precondition_changed"),
                         putgd::strings::storage::gcs_worker_main::a_file_with_name_already(),
                         {{"requestStage", QStringLiteral("upload")}, {"httpStatus", 412}}};
                return {};
            }
            if (r.status == 401 && !client_.ensureToken(true)) continue;
            if (r.transport || r.status >= 500 || r.status == 408 || r.status == 429) {
                if (!synthetic_ && body.consumed() < body.size()) {
                    if (r.aborted && cancelled.load()) {
                        error = {QStringLiteral("cancelled"), putgd::strings::storage::gcs_worker_main::cancelled_before_google_cloud_storage(), {}};
                        return {};
                    }
                    error = Client::failure(r, QStringLiteral("upload"));
                    continue;
                }
                Error lookup;
                const auto live = fetchLiveObject(key, lookup);
                if (live && matchesPublication(*live, publication, artifact.sha256, artifact.bytes)) return *live;
                if (!live) { error = lookup; uncertain = true; return {}; }
                if (r.transport && !synthetic_) {
                    error = r.aborted && cancelled.load() ? stoppedError() : Client::failure(r, QStringLiteral("upload"));
                    uncertain = true;
                    return {};
                }
                if (r.aborted && cancelled.load()) { error = stoppedError(); uncertain = synthetic_; return {}; }
                error = Client::failure(r, QStringLiteral("upload"));
                if (synthetic_) { uncertain = true; return {}; }
                continue;
            }
            error = Client::failure(r, QStringLiteral("upload"));
            return {};
        }
        return {};
    }

    QJsonObject uploadResumable(const Artifact& artifact, const QString& key, const QString& publication,
                                const QByteArray& expectedMd5Base64, const QString& precondition,
                                Error& error, bool& uncertain, bool& collision) {
        const qint64 chunkSize = qMax(chunkGranularityBytes, (policy_.chunkBytes / chunkGranularityBytes) * chunkGranularityBytes);
        auto journal = request_["resume"].toObject();
        QString uploadUri;
        qint64 offset = 0;

        const auto validCommitMetadata = [&](const QJsonObject& obj) -> bool {
            if (obj["generation"].toString().isEmpty() || obj["metageneration"].toString().isEmpty()) return false;
            if (obj["name"].toString() != key) return false;
            bool sizeOk = false;
            const qint64 sz = obj["size"].toString().toLongLong(&sizeOk);
            if (!sizeOk || sz != artifact.bytes) return false;
            const auto md5Hash = obj["md5Hash"].toString();
            if (!expectedMd5Base64.isEmpty() && !md5Hash.isEmpty() && md5Hash.toLatin1() != expectedMd5Base64) return false;
            return true;
        };

        const auto confirmCommitted = [&](const Response& resp, const QString& stage) -> QJsonObject {
            if (validCommitMetadata(resp.json)) {
                progress(QStringLiteral("uploading"), artifact.bytes, artifact.bytes);
                checkpoint({});
                return resp.json;
            }
            // Server answered 200/201 without complete, verified object metadata: reconcile live object
            // before clearing the journal, otherwise keep the journal and return unknown.
            Error lookup;
            const auto live = fetchLiveObject(key, lookup);
            if (live && matchesPublication(*live, publication, artifact.sha256, artifact.bytes) && validCommitMetadata(*live)) {
                progress(QStringLiteral("uploading"), artifact.bytes, artifact.bytes);
                checkpoint({});
                return *live;
            }
            uncertain = true;
            error = recoveryError(QStringLiteral("gcs_upload_unconfirmed"), putgd::strings::storage::gcs_worker_main::google_cloud_storage_accepted_the_3(), strings::storage::recovery::check_before_resending(), {{"requestStage", stage}});
            return {};
        };

        if (journal["uploadId"].isString() && !journal["uploadId"].toString().isEmpty()) {
            const auto savedUri = journal["uploadId"].toString();
            if (journal["bucket"].toString() == bucket() && journal["key"].toString() == key &&
                journal["artifactId"].toString() == artifact.id && journal["sha256"].toString() == artifact.sha256 &&
                qint64(journal["bytes"].toDouble()) == artifact.bytes && validUploadUri(savedUri, settings())) {
                // Probe saved resumable session offset.
                const auto probe = client_.apiCall("PUT", QUrl(savedUri, QUrl::StrictMode),
                                                   {{"Content-Length", "0"},
                                                    {"Content-Range", "bytes */" + QByteArray::number(artifact.bytes)}},
                                                   {}, true);
                if (probe.ok()) return confirmCommitted(probe, QStringLiteral("resumable_probe"));
                if (probe.status == 308) {
                    uploadUri = savedUri;
                    qint64 confirmed = 0;
                    const auto rangeStatus = parseConfirmedOffset(probe.range, artifact.bytes, confirmed);
                    if (rangeStatus == RangeParseStatus::Malformed) {
                        error = {QStringLiteral("gcs_protocol"),
                                 putgd::strings::storage::gcs_worker_main::google_cloud_storage_returned_an(),
                                 {{"requestStage", QStringLiteral("resumable_probe")}}};
                        return {};
                    }
                    if (rangeStatus == RangeParseStatus::OutOfRange) {
                        error = {QStringLiteral("gcs_protocol"),
                                 putgd::strings::storage::gcs_worker_main::google_cloud_storage_returned_an_2(),
                                 {{"requestStage", QStringLiteral("resumable_probe")}}};
                        return {};
                    }
                    offset = confirmed;
                } else if (probe.status == 412) {
                    checkpoint({});
                    collision = true;
                    error = Client::failure(probe, QStringLiteral("resumable_probe"));
                    return {};
                } else if (probe.status == 404 || probe.status == 410) {
                    checkpoint({});
                } else {
                    error = Client::failure(probe, QStringLiteral("resumable_probe"));
                    uncertain = probe.transport || probe.status >= 500;
                    return {};
                }
            } else {
                // Retain the saved journal and report the cleanup failure until abandonment is confirmed.
                if (const auto abortErr = abortResumableSession(savedUri)) {
                    error = abortErr;
                    error.details["incompleteUpload"] = true;
                    return {};
                }
                if (auto e = checkpoint({})) {
                    error = e;
                    return {};
                }
            }
        }

        if (uploadUri.isEmpty()) {
            if (cancelled.load()) { error = stoppedError(); return {}; }
            const QByteArray metaBytes = QJsonDocument(buildObjectMetadata(key, artifact, publication)).toJson(QJsonDocument::Compact);
            const QByteArray mime = artifact.mime.isEmpty() ? QByteArray("application/octet-stream") : artifact.mime.toUtf8();
            const QUrl initUrl = uploadEndpointUrl(QStringLiteral("uploadType=resumable&") + precondition);
            const auto init = client_.apiCall("POST", initUrl,
                                              {{"Content-Type", "application/json; charset=UTF-8"},
                                               {"X-Upload-Content-Type", mime},
                                               {"X-Upload-Content-Length", QByteArray::number(artifact.bytes)}},
                                              metaBytes, false);
            if (init.status == 412) {
                collision = true;
                error = {QStringLiteral("precondition_changed"),
                         putgd::strings::storage::gcs_worker_main::a_file_with_name_already(),
                         {{"requestStage", QStringLiteral("resumable_start")}, {"httpStatus", 412}}};
                return {};
            }
            if (!init.ok() || init.location.isEmpty() || !validUploadUri(init.location, settings())) {
                error = init.ok() ? Error{QStringLiteral("gcs_protocol"),
                                          putgd::strings::storage::gcs_worker_main::google_cloud_storage_started_a(),
                                          {{"requestStage", QStringLiteral("resumable_start")}}}
                                  : Client::failure(init, QStringLiteral("resumable_start"));
                return {};
            }
            uploadUri = init.location;
            journal = {{"schemaVersion", 1}, {"bucket", bucket()}, {"key", key}, {"uploadId", uploadUri},
                       {"artifactId", artifact.id}, {"sha256", artifact.sha256}, {"bytes", double(artifact.bytes)}};
            if (auto e = checkpoint(journal)) {
                abortResumableSession(uploadUri);
                error = e;
                return {};
            }
        }

        const auto failAndAbort = [&](Error cause, bool keepJournalForRetry) -> QJsonObject {
            error = std::move(cause);
            if (!keepJournalForRetry) {
                const auto abortErr = abortResumableSession(uploadUri);
                if (abortErr) {
                    error.details["incompleteUpload"] = true;
                    error.details["abortError"] = QJsonObject{{"code", abortErr.code}, {"message", abortErr.message}};
                } else {
                    checkpoint({});
                }
            }
            return {};
        };

        int consecutiveRetries = 0;
        int noProgressCount = 0;
        while (offset < artifact.bytes || (artifact.bytes == 0 && offset == 0)) {
            if (cancelled.load()) return failAndAbort(stoppedError(), false);
            const qint64 len = qMin(chunkSize, artifact.bytes - offset);
            const bool isFinalChunk = (offset + len >= artifact.bytes);
            const QByteArray contentRange = artifact.bytes == 0
                                                ? QByteArray("bytes */0")
                                                : "bytes " + QByteArray::number(offset) + "-" +
                                                      QByteArray::number(offset + len - 1) + "/" +
                                                      QByteArray::number(artifact.bytes);
            OneShot chunk(artifact.path, offset, len);
            if (len > 0 && !chunk.open(QIODevice::ReadOnly)) {
                return failAndAbort({QStringLiteral("artifact_invalid"),
                                     putgd::strings::storage::common::couldnt_read_the_temporary_upload(), {}}, false);
            }
            const auto r = client_.apiCall("PUT", QUrl(uploadUri, QUrl::StrictMode),
                                           {{"Content-Length", QByteArray::number(len)},
                                            {"Content-Range", contentRange}},
                                           {}, false, len > 0 ? &chunk : nullptr,
                                           [&](qint64 sent) { progress(QStringLiteral("uploading"), qMin(offset + sent, artifact.bytes), artifact.bytes); },
                                           true);
            if (r.ok()) return confirmCommitted(r, QStringLiteral("resumable_chunk"));
            if (r.status == 308) {
                consecutiveRetries = 0;
                // Per GCS resumable upload spec, HTTP 308 without a Range header means 0 bytes
                // have been persisted by the server. Never advance past server-confirmed bytes.
                qint64 confirmed = 0;
                const auto rangeStatus = parseConfirmedOffset(r.range, qMin(offset + len, artifact.bytes), confirmed);
                if (rangeStatus == RangeParseStatus::Malformed) {
                    return failAndAbort({QStringLiteral("gcs_protocol"),
                                         putgd::strings::storage::gcs_worker_main::google_cloud_storage_returned_an_3(),
                                         {{"requestStage", QStringLiteral("resumable_chunk")}}}, true);
                }
                if (rangeStatus == RangeParseStatus::OutOfRange) {
                    return failAndAbort({QStringLiteral("gcs_protocol"),
                                         putgd::strings::storage::gcs_worker_main::google_cloud_storage_returned_an_4(),
                                         {{"requestStage", QStringLiteral("resumable_chunk")}}}, true);
                }
                if (confirmed <= offset) {
                    ++noProgressCount;
                    if (noProgressCount > 3) {
                        return failAndAbort({QStringLiteral("gcs_protocol"),
                                             putgd::strings::storage::gcs_worker_main::google_cloud_storage_stopped_confirming(),
                                             {{"requestStage", QStringLiteral("resumable_chunk")}}}, true);
                    }
                    offset = confirmed;
                    QThread::msleep(400 * noProgressCount);
                    continue;
                }
                noProgressCount = 0;
                offset = confirmed;
                progress(QStringLiteral("uploading"), offset, artifact.bytes);
                continue;
            }
            if (r.status == 412) {
                collision = true;
                checkpoint({});
                error = {QStringLiteral("precondition_changed"),
                         putgd::strings::storage::gcs_worker_main::a_file_with_name_already(),
                         {{"requestStage", QStringLiteral("resumable_chunk")}, {"httpStatus", 412}}};
                return {};
            }
            if (r.aborted && cancelled.load()) {
                // If all bytes of the final chunk were already handed to the transport, GCS may have
                // committed the object: check before declaring non-publication, otherwise stay unknown.
                if (isFinalChunk && chunk.consumed() >= len) {
                    Error lookup;
                    const auto live = fetchLiveObject(key, lookup);
                    if (live && matchesPublication(*live, publication, artifact.sha256, artifact.bytes)) {
                        progress(QStringLiteral("uploading"), artifact.bytes, artifact.bytes);
                        checkpoint({});
                        return *live;
                    }
                    uncertain = true;
                    error = stoppedError();
                    return {};
                }
                return failAndAbort(stoppedError(), false);
            }
            if (r.transport || r.status == 408 || r.status == 429 || r.status >= 500) {
                ++consecutiveRetries;
                if (consecutiveRetries <= 3) {
                    QThread::msleep(400 * consecutiveRetries);
                    const auto probe = client_.apiCall("PUT", QUrl(uploadUri, QUrl::StrictMode),
                                                       {{"Content-Length", "0"},
                                                        {"Content-Range", "bytes */" + QByteArray::number(artifact.bytes)}},
                                                       {}, true);
                    if (probe.ok()) return confirmCommitted(probe, QStringLiteral("resumable_probe"));
                    if (probe.status == 308) {
                        qint64 confirmed = 0;
                        const auto rangeStatus = parseConfirmedOffset(probe.range, qMin(offset + len, artifact.bytes), confirmed);
                        if (rangeStatus == RangeParseStatus::Malformed) {
                            return failAndAbort({QStringLiteral("gcs_protocol"),
                                                 putgd::strings::storage::gcs_worker_main::google_cloud_storage_returned_an_5(),
                                                 {{"requestStage", QStringLiteral("resumable_probe")}}}, true);
                        }
                        if (rangeStatus == RangeParseStatus::OutOfRange) {
                            return failAndAbort({QStringLiteral("gcs_protocol"),
                                                 putgd::strings::storage::gcs_worker_main::google_cloud_storage_returned_an_6(),
                                                 {{"requestStage", QStringLiteral("resumable_probe")}}}, true);
                        }
                        offset = confirmed;
                        continue;
                    }
                    if (probe.status == 412) {
                        collision = true;
                        checkpoint({});
                        error = Client::failure(probe, QStringLiteral("resumable_probe"));
                        return {};
                    }
                }
                // Check if final chunk actually committed before declaring unknown.
                if (isFinalChunk) {
                    Error lookup;
                    const auto live = fetchLiveObject(key, lookup);
                    if (live && matchesPublication(*live, publication, artifact.sha256, artifact.bytes)) {
                        checkpoint({});
                        return *live;
                    }
                }
                uncertain = isFinalChunk || r.transport || r.status >= 500;
                error = Client::failure(r, QStringLiteral("resumable_chunk"));
                return {}; // Keep journal so explicit Retry can resume or Cleanup can abandon.
            }
            return failAndAbort(Client::failure(r, QStringLiteral("resumable_chunk")), false);
        }
        error = {QStringLiteral("gcs_protocol"), putgd::strings::storage::gcs_worker_main::resumable_upload_ended_without_confirmation(), {}};
        uncertain = true;
        return {};
    }

    QJsonObject reconcile(Error& error) {
        const auto reference = request_["objectReference"].toObject();
        const auto key = reference["key"].isString() ? reference["key"].toString()
                                                     : objectName(settings(), request_["candidate"].toString());
        const auto artifact = Artifact::fromJson(request_["artifact"].toObject());
        const auto publication = request_["publicationId"].toString();
        const auto live = fetchLiveObject(key, error);
        if (!live) return {{"status", QStringLiteral("unknown")}};
        if (live->isEmpty()) return {{"status", QStringLiteral("missing")}};
        if (!matchesPublication(*live, publication, artifact.sha256, artifact.bytes))
            return {{"status", QStringLiteral("foreign")}};
        const auto built = buildReceipt(key, *live, publication, artifact.sha256, artifact.bytes, {}, error);
        if (!built) return {{"status", QStringLiteral("unknown")}};
        return result(QStringLiteral("own"), *built);
    }

    QString identity(const StorageReceipt& expected, Error& error) {
        const auto ref = expected.objectReference;
        const auto key = ref["key"].toString();
        const auto expectedGen = ref["generation"].toString();
        const auto expectedMetagen = ref["metageneration"].toString();
        const auto expectedEtag = ref["etag"].toString();
        const auto expectedSha256 = ref["sha256"].toString();
        const qint64 expectedBytes = qint64(ref["bytes"].toDouble(-1));
        if (key.isEmpty() || expectedGen.isEmpty()) {
            error = {QStringLiteral("gcs_receipt_invalid"), putgd::strings::storage::gcs_worker_main::the_saved_receipt_is_missing(), {}};
            return QStringLiteral("unknown");
        }
        const auto live = fetchLiveObject(key, error);
        if (!live) return QStringLiteral("unknown");
        if (live->isEmpty()) return QStringLiteral("missing");
        if ((*live)["name"].toString() != key ||
            (*live)["generation"].toString() != expectedGen ||
            (!expectedMetagen.isEmpty() && (*live)["metageneration"].toString() != expectedMetagen) ||
            (!expectedEtag.isEmpty() && !(*live)["etag"].toString().isEmpty() && (*live)["etag"].toString() != expectedEtag))
            return QStringLiteral("foreign");
        const auto meta = (*live)["metadata"].toObject();
        if (!expected.publicationId.isEmpty() && meta["putgd-publication-id"].toString() != expected.publicationId)
            return QStringLiteral("foreign");
        if (!expectedSha256.isEmpty() && !meta["putgd-sha256"].toString().isEmpty() && meta["putgd-sha256"].toString() != expectedSha256)
            return QStringLiteral("foreign");
        bool sizeOk = false;
        const qint64 actualBytes = (*live)["size"].toString().toLongLong(&sizeOk);
        if (sizeOk && expectedBytes >= 0 && actualBytes != expectedBytes) return QStringLiteral("foreign");
        return QStringLiteral("own");
    }

    QJsonObject stat(Error& error) {
        const auto expected = StorageReceipt::fromJson(request_["receipt"].toObject());
        const auto status = identity(expected, error);
        // Never mutate directUrl or linkExpiresAt during stat.
        return status == QLatin1String("own") ? result(QStringLiteral("own"), expected)
                                              : QJsonObject{{"status", status}};
    }

    QJsonObject refreshLink(Error& error) {
        const auto current = stat(error);
        if (error || current["status"].toString() != QLatin1String("own")) return current;
        auto saved = StorageReceipt::fromJson(request_["receipt"].toObject());
        if (saved.destination.settings["linkMode"].toString() != QLatin1String("signed")) {
            error = {QStringLiteral("link_refresh_unsupported"), putgd::strings::storage::gcs_worker_main::link_does_not_expire(), {}};
            return {};
        }
        QString expiresAt;
        const auto key = saved.objectReference["key"].toString();
        saved.directUrl = generateLink(key, expiresAt, error);
        if (error) return {};
        saved.objectReference["linkExpiresAt"] = expiresAt;
        return result(QStringLiteral("own"), saved);
    }

    QJsonObject remove(Error& error, bool& uncertain) {
        const auto expected = StorageReceipt::fromJson(request_["receipt"].toObject());
        auto progress = request_["progress"].toObject();
        const auto target = expected.toJson();
        if (progress.contains("target") && progress["target"].toObject() != target)
            return {{"status", QStringLiteral("changed")}, {"progress", progress}};
        progress["schemaVersion"] = 1;
        progress["target"] = target;
        const auto previousPhase = progress.value("phase");
        const auto phase = previousPhase.toString();
        if (phase == QLatin1String("done")) return {{"status", QStringLiteral("removed")}, {"progress", progress}};

        const auto finish = [&](const QString& status) {
            progress["phase"] = QStringLiteral("done");
            if (auto e = checkpoint(progress)) {
                error = e;
                return QJsonObject{{"status", QStringLiteral("unknown")}, {"progress", progress}};
            }
            return QJsonObject{{"status", status}, {"progress", progress}};
        };

        const auto ref = expected.objectReference;
        const auto key = ref["key"].toString();
        const auto gen = ref["generation"].toString();
        const auto metagen = ref["metageneration"].toString();

        const auto status = identity(expected, error);
        if (status == QLatin1String("missing")) {
            if (phase == QLatin1String("delete_intent") || phase == QLatin1String("purge_generation_intent")) {
                // Verify whether our exact generation is also gone (e.g. versioned bucket).
                Error verErr;
                const auto versioned = fetchLiveObject(key, verErr, gen);
                if (!versioned) { error = verErr; uncertain = true; return {{"status", QStringLiteral("unknown")}, {"progress", progress}}; }
                if (versioned->isEmpty()) return finish(QStringLiteral("removed"));
                if (isCancelled()) { error = stoppedError(); return {{"status", QStringLiteral("failed")}, {"progress", progress}}; }
                // Durable checkpoint BEFORE sending destructive noncurrent-generation purge.
                progress["phase"] = QStringLiteral("purge_generation_intent");
                progress["generation"] = gen;
                if (auto e = checkpoint(progress)) {
                    error = e;
                    progress["phase"] = previousPhase;
                    return {{"status", QStringLiteral("failed")}, {"progress", progress}};
                }
                // Still present as noncurrent version: permanently purge that exact generation.
                QString q = QStringLiteral("generation=") + rfc3986Encode(gen);
                if (!metagen.isEmpty()) q += QStringLiteral("&ifMetagenerationMatch=") + rfc3986Encode(metagen);
                const auto purge = client_.apiCall("DELETE", objectMetadataUrl(key, q), {}, {}, false);
                if (purge.ok() || purge.status == 404) return finish(QStringLiteral("removed"));
                if (purge.status == 412) return {{"status", QStringLiteral("changed")}, {"progress", progress}};
                error = Client::failure(purge, QStringLiteral("delete"));
                uncertain = purge.transport || purge.status >= 500;
                return {{"status", uncertain ? QStringLiteral("unknown") : QStringLiteral("failed")}, {"progress", progress}};
            }
            return finish(QStringLiteral("missing"));
        }
        if (status == QLatin1String("foreign")) return {{"status", QStringLiteral("changed")}, {"progress", progress}};
        if (status != QLatin1String("own")) return {{"status", QStringLiteral("unknown")}, {"progress", progress}};
        if (isCancelled()) { error = stoppedError(); return {{"status", QStringLiteral("failed")}, {"progress", progress}}; }

        // Durable checkpoint BEFORE sending destructive DELETE.
        progress["phase"] = QStringLiteral("delete_intent");
        if (auto e = checkpoint(progress)) {
            error = e;
            progress["phase"] = previousPhase;
            return {{"status", QStringLiteral("failed")}, {"progress", progress}};
        }

        // Permanent, atomic conditional deletion of this exact live generation & metageneration.
        // Works on both non-versioned and versioned buckets without leaving noncurrent copies behind.
        QString query = QStringLiteral("generation=") + rfc3986Encode(gen) +
                        QStringLiteral("&ifGenerationMatch=") + rfc3986Encode(gen);
        if (!metagen.isEmpty()) query += QStringLiteral("&ifMetagenerationMatch=") + rfc3986Encode(metagen);

        const auto del = client_.apiCall("DELETE", objectMetadataUrl(key, query), {}, {}, false);
        if (del.ok()) return finish(QStringLiteral("removed"));
        if (del.status == 404) return finish(phase == QLatin1String("delete_intent") || phase == QLatin1String("purge_generation_intent") ? QStringLiteral("removed") : QStringLiteral("missing"));
        if (del.status == 412) return {{"status", QStringLiteral("changed")}, {"progress", progress}};

        // Ambiguous outcome: check if both live and specific generation are gone.
        Error again;
        const auto after = fetchLiveObject(key, again, gen);
        if (after && after->isEmpty()) return finish(QStringLiteral("removed"));
        error = Client::failure(del, QStringLiteral("delete"));
        uncertain = del.transport || del.status >= 500;
        return {{"status", uncertain ? QStringLiteral("unknown") : QStringLiteral("failed")}, {"progress", progress}};
    }

    QJsonObject abandon(Error& error) {
        const auto journal = request_["journal"].toObject();
        const auto uri = journal["uploadId"].toString();
        if (uri.isEmpty()) return {};
        if (journal["bucket"].toString() != bucket() || !validUploadUri(uri, settings())) {
            error = {QStringLiteral("gcs_journal_invalid"),
                     putgd::strings::storage::gcs_worker_main::the_saved_resumable_upload_does_not(), {}};
            return {};
        }
        error = abortResumableSession(uri);
        return {};
    }

    QJsonObject testDestination(Error& error) {
        QJsonObject out{{"linkMode", settings()["linkMode"]}};

        const auto synthetic = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto bytes = QByteArray("put.gd connection test " + synthetic.toUtf8() + "\n");
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("synthetic.txt"));
        QFile file(path);
        if (!dir.isValid() || !file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
            error = {QStringLiteral("synthetic_artifact_failed"),
                     putgd::strings::storage::common::couldnt_create_a_temporary_test(), {}};
            return out;
        }
        file.close();

        Artifact artifact;
        artifact.id = QStringLiteral("synthetic-") + synthetic;
        artifact.path = path;
        artifact.name = QStringLiteral("putgd-test-") + synthetic + QStringLiteral(".txt");
        artifact.mime = QStringLiteral("text/plain");
        artifact.bytes = bytes.size();
        artifact.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());

        if (cancelled.load()) {
            error = stoppedError();
            return out;
        }

        request_["candidate"] = artifact.name;
        const auto checked = checkName(error);
        if (error || checked["status"].toString() != QLatin1String("absent")) {
            if (!error) error = {QStringLiteral("synthetic_collision"),
                                 putgd::strings::storage::common::couldnt_reserve_a_temporary_test(), {}};
            return out;
        }
        request_["artifact"] = artifact.toJson();
        request_["publicationId"] = synthetic;
        request_["condition"] = QStringLiteral("absent");
        request_["objectReference"] = checked["objectReference"];
        request_["concurrencyToken"] = QString();
        request_["resume"] = QJsonObject{};

        if (auto e = checkpoint({{"schemaVersion", 1}, {"phase", QStringLiteral("synthetic_upload_intent")},
                                 {"destination", destination_.toJson()}, {"objectReference", checked["objectReference"]},
                                 {"publicationId", synthetic}, {"sha256", artifact.sha256}, {"bytes", double(artifact.bytes)}})) {
            error = e;
            return out;
        }

        synthetic_ = true;
        bool uncertain = false;
        const auto uploaded = upload(error, uncertain);
        synthetic_ = false;
        out["uploadStatus"] = uploaded["status"].toString(uncertain || !error ? QStringLiteral("unknown") : QStringLiteral("failed"));
        if (error || uploaded["status"].toString() != QLatin1String("uploaded")) return out;

        const auto receipt = StorageReceipt::fromJson(uploaded["receipt"].toObject());
        // Strip query parameters (V4 signature) before recording in test journals or output.
        auto recorded = receipt;
        recorded.directUrl = scrubbedUrl(recorded.directUrl);
        out["receipt"] = recorded.toJson();
        if (auto e = checkpoint({{"schemaVersion", 1}, {"phase", QStringLiteral("synthetic_uploaded")}, {"receipt", recorded.toJson()}}))
            error = e;

        // Fresh unauthenticated GET of the exact link put.gd would copy.
        const bool signedMode = settings()["linkMode"].toString() == QLatin1String("signed");
        int linkStatus = 0;
        bool linkReachable = false;
        bool unsignedDenied = true;
        if (!cancelled.load()) {
            const auto fetched = client_.sendAnonymousGet(QUrl(receipt.directUrl, QUrl::StrictMode), true);
            linkStatus = fetched.status;
            linkReachable = fetched.status == 200 && fetched.body == bytes;
            if (signedMode && !cancelled.load()) {
                // In signed (private bucket) mode, unsigned anonymous access must also be denied (401/403).
                const auto unsignedFetched = client_.sendAnonymousGet(QUrl(recorded.directUrl, QUrl::StrictMode), true);
                unsignedDenied = unsignedFetched.status == 401 || unsignedFetched.status == 403;
                out["signedReachable"] = linkReachable;
                out["unsignedDenied"] = unsignedDenied;
            }
        }
        out["publicReachable"] = !cancelled.load() && linkReachable && unsignedDenied;

        // Conditional cleanup of the exact test generation (shielded from cancellation so the test object
        // isn't orphaned, while preserving any cancellation received before or during cleanup).
        request_["receipt"] = recorded.toJson();
        request_["progress"] = QJsonObject{};
        Error cleanup;
        bool cleanupUncertain = false;
        QJsonObject removed;
        {
            CancelShield shield;
            removed = remove(cleanup, cleanupUncertain);
        }
        out["cleanupStatus"] = removed["status"];
        out["cleanupProgress"] = removed["progress"];

        if (cancelled.load()) {
            error = cleanup ? cleanup : stoppedError();
            return out;
        }

        // Probe resumable upload initiate + cancel without uploading object data.
        // Record the created session URI durably before cancelling and preserve it if cancel fails.
        const auto resumableName = objectName(settings(), QStringLiteral("putgd-test-resumable-") + synthetic + QStringLiteral(".txt"));
        QJsonObject resumable;
        Error resumableError;
        if (auto e = checkpoint({{"schemaVersion", 1}, {"phase", QStringLiteral("synthetic_resumable_intent")},
                                 {"destination", destination_.toJson()}, {"name", resumableName}})) {
            resumable["start"] = QStringLiteral("skipped");
            resumableError = e;
        } else {
            const QByteArray meta = QJsonDocument(QJsonObject{{"name", resumableName}, {"contentType", QStringLiteral("text/plain")}}).toJson(QJsonDocument::Compact);
            const auto init = client_.apiCall("POST", uploadEndpointUrl(QStringLiteral("uploadType=resumable&ifGenerationMatch=0")),
                                              {{"Content-Type", "application/json; charset=UTF-8"},
                                               {"X-Upload-Content-Type", "text/plain"},
                                               {"X-Upload-Content-Length", "0"}},
                                              meta, false);
            const bool started = init.ok() && !init.location.isEmpty() && validUploadUri(init.location, settings());
            resumable["start"] = started ? QStringLiteral("ok") : (init.transport || init.status >= 500 ? QStringLiteral("unknown") : QStringLiteral("failed"));
            if (!started) {
                resumableError = init.ok() ? Error{QStringLiteral("gcs_resumable_unconfirmed"),
                                                   putgd::strings::storage::gcs_worker_main::google_cloud_storage_started_the(), {}}
                                           : Client::failure(init, QStringLiteral("resumable_start"));
            } else {
                const QString sessionUri = init.location;
                if (auto e = checkpoint({{"schemaVersion", 1}, {"phase", QStringLiteral("synthetic_resumable_started")},
                                         {"destination", destination_.toJson()}, {"name", resumableName}, {"uploadId", sessionUri}})) {
                    // Best-effort abort so a newly created session isn't left active without a durable record.
                    const auto abortErr = abortResumableSession(sessionUri);
                    resumable["cancel"] = abortErr ? QStringLiteral("not_confirmed") : QStringLiteral("cancelled");
                    if (abortErr) resumable["uploadId"] = sessionUri;
                    resumableError = e;
                } else {
                    const auto abortErr = abortResumableSession(sessionUri);
                    resumable["cancel"] = abortErr ? QStringLiteral("not_confirmed") : QStringLiteral("cancelled");
                    if (abortErr) {
                        resumable["uploadId"] = sessionUri;
                        resumableError = abortErr;
                    }
                    QJsonObject finishedCp{{"schemaVersion", 1}, {"phase", QStringLiteral("synthetic_resumable_finished")},
                                           {"destination", destination_.toJson()}, {"name", resumableName}, {"cancel", resumable["cancel"]}};
                    if (abortErr) finishedCp["uploadId"] = sessionUri;
                    if (auto e = checkpoint(finishedCp); e && !resumableError)
                        resumableError = e;
                }
            }
        }
        out["resumable"] = resumable;

        if (cleanup) error = cleanup;
        else if (error) {}
        else if (!out["publicReachable"].toBool()) {
            error = {QStringLiteral("public_url_unreachable"),
                     signedMode
                         ? (linkReachable && !unsignedDenied
                                ? putgd::strings::storage::gcs_worker_main::uploads_work_the_v4_link()
                                : putgd::strings::storage::gcs_worker_main::uploads_work_but_expiring_link())
                         : putgd::strings::storage::gcs_worker_main::uploads_work_but_the_link(),
                     {{"httpStatus", linkStatus}}};
        } else if (resumableError) {
            error = resumableError;
        } else if (cancelled.load()) {
            error = stoppedError();
        }
        return out;
    }
};
}
}

int main(int argc, char** argv) {
    return putgd::gcs::stdio.runSession(argc, argv, "putgd-gcs-worker", putgd::buildManifestJson(), putgd::useHostCaBundle,
        [](const putgd::worker::Stdio::Serve& serve) {
            QNetworkAccessManager nam;
            nam.setCookieJar(new putgd::gcs::NoCookies);
            nam.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
            putgd::gcs::SessionTokenCache tokenCache;
            serve([&](QJsonObject& request, putgd::Error& error, bool& uncertain) {
                putgd::gcs::cancelShielded = false;
                const auto method = request["method"].toString();
                const auto destination = request["destination"].toObject();
                const auto settings = destination["settings"].toObject();
                const auto apiUrl = settings["apiUrl"].toString();
                const auto creds = request["credentials"].toObject();
                auto json = creds[putgd::gcs::serviceAccountKey()].toString();
                request.remove("credentials");
                if (auto e = putgd::gcs::validateSettings(settings); e) {
                    json.fill(QChar('\0'));
                    error = std::move(e);
                    request = {};
                    return QJsonObject{};
                }
                const auto parsed = putgd::gcs::parseServiceAccountJson(json, putgd::gcs::isLoopbackUrl(apiUrl), &error);
                json.fill(QChar('\0'));
                if (!parsed) { request = {}; return QJsonObject{}; }
                putgd::gcs::Worker worker(nam, request, *parsed,
                                          method == QLatin1String("testDestination") ? nullptr : &tokenCache);
                request = {};
                auto result = worker.run(error, uncertain);
                if (error) tokenCache.clear();
                return result;
            });
        });
}
