#include "core/Recovery.h"
// putgd-webdav-worker: one Nextcloud or WebDAV request per process (#1872).
//
// The resident writes one request line on stdin: {schemaVersion:1, method, destination,
// credentials:{user, password}, ...}. The password (a Nextcloud app password or a WebDAV
// password) arrives only there, never in argv or the environment, and is never echoed.
// Later stdin lines are {"ack":true} or {"ack":false,"error":{...}} for a checkpoint, and
// {"cancel":true}. A closed stdin cancels. The worker writes newline JSON on stdout:
// {"event":"progress",...}, {"event":"checkpoint","journal":{...}} (it then waits for the
// ack before relying on what it journaled), {"event":"signIn","url":...} once during a
// Nextcloud Login Flow v2, and one final {"ok":true,"result":{...}} or
// {"ok":false,"error":{...},"uncertain":bool}. All HTTP happens here (Qt Network); the
// resident links none of it.
#include "DavCommon.h"
#include "core/BuildInfo.h"
#include "core/ByteSize.h"
#include "core/CaBundle.h"
#include "core/StorageProvider.h"
#include "storage/http/HttpCommon.h"
#include "storage/worker/WorkerStdio.h"
#include "core/StringsList.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <QSslCertificate>
#include <QSslError>
#include <QTemporaryDir>
#include <QThread>
#include <QTimeZone>
#include <QTimer>
#include <QUrlQuery>
#include <QUuid>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <atomic>
#include <cstring>
#include <memory>
#include <optional>
#include "putgd/strings/storage.h"
namespace putgd::dav {
namespace {
constexpr qint64 maximumLine = 256 * 1024;
constexpr qsizetype maximumReplyBytes = 4 * 1024 * 1024;
worker::Stdio stdio{maximumLine, "webdav"};
auto& cancelled = stdio.cancelled;
Error checkpoint(const QJsonObject& journal) { return stdio.checkpoint(journal); }
Error stoppedError() { return {"cancelled", putgd::strings::storage::dav_worker_main::cancelled_requests_already_sent_to(), {}}; }
using Headers = QList<QPair<QByteArray, QByteArray>>;

// A request body read exactly once (a file range or bytes). Qt Network silently sends a
// request again when the server closes the connection before replying; a body it cannot
// rewind turns that into an error, so no upload is ever repeated behind put.gd's back.
class OneShot final : public QIODevice {
public:
    explicit OneShot(QByteArray bytes) : bytes_(std::move(bytes)), length_(bytes_.size()) {}
    OneShot(const QString& path, qint64 offset, qint64 length) : file_(path), offset_(offset), length_(length), fromFile_(true) {}
    bool open(OpenMode mode) override {
        if (fromFile_ && (!file_.open(QIODevice::ReadOnly) || !file_.seek(offset_))) return false;
        return QIODevice::open(mode);
    }
    void close() override { if (fromFile_) file_.close(); QIODevice::close(); }
    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return (length_ - read_) + QIODevice::bytesAvailable(); }
    bool atEnd() const override { return read_ >= length_ && QIODevice::bytesAvailable() == 0; }
    bool reset() override { return false; }
    // Never zero: newer Qt drops an upload device of size zero, and with it the guard
    // against a silent resend. An empty body is still sent with Content-Length: 0.
    qint64 size() const override { return qMax<qint64>(length_, 1); }
    qint64 length() const { return length_; }
    bool consumed() const { return read_ >= length_; }
protected:
    qint64 readData(char* data, qint64 maximum) override {
        const auto want = qMin(maximum, length_ - read_);
        if (want <= 0) return read_ >= length_ ? -1 : 0;
        qint64 n = 0;
        if (fromFile_) n = file_.read(data, want);
        else { std::memcpy(data, bytes_.constData() + read_, size_t(want)); n = want; }
        if (n > 0) read_ += n;
        return n;
    }
    qint64 writeData(const char*, qint64) override { return -1; }
private:
    QByteArray bytes_;
    QFile file_;
    qint64 offset_ = 0, length_ = 0, read_ = 0;
    bool fromFile_ = false;
};

struct Reply {
    int status = 0;            // HTTP status; 0 when no reply arrived
    QByteArray body;
    Headers headers;
    bool reached = false;      // the whole request was handed to the transport
    bool stopped = false, deadline = false, oversized = false;
    QString detail;            // bounded transport description, never request data
    QList<QSslError> tls;      // certificate problems the handshake met
    bool tlsFailed = false;    // the secure connection failed, with or without a certificate problem named
    QString header(const char* name) const {
        for (const auto& [key, value] : headers) if (key.compare(name, Qt::CaseInsensitive) == 0) return QString::fromUtf8(value);
        return {};
    }
    bool ok() const { return status >= 200 && status < 300; }
    QJsonObject ocs() const { return QJsonDocument::fromJson(body).object()["ocs"].toObject(); }
    QJsonValue data() const { return ocs()["data"]; }
    QString ocsMessage() const { return http::boundedMessage(ocs()["meta"].toObject()["message"].toString(), 200); }
};
QString transportReason(QNetworkReply::NetworkError error) {
    switch (error) {
    case QNetworkReply::ConnectionRefusedError: return putgd::strings::storage::transport::connection_refused();
    case QNetworkReply::RemoteHostClosedError: return putgd::strings::storage::transport::the_server_closed_the_connection();
    case QNetworkReply::HostNotFoundError: return putgd::strings::storage::transport::host_not_found();
    case QNetworkReply::TimeoutError: return putgd::strings::storage::transport::timed_out();
    case QNetworkReply::SslHandshakeFailedError: return putgd::strings::storage::transport::the_secure_connection_failed();
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError: return putgd::strings::storage::transport::the_network_is_unavailable();
    case QNetworkReply::ContentReSendError: return putgd::strings::storage::transport::the_connection_closed_before_the();
    case QNetworkReply::OperationCanceledError: return putgd::strings::storage::transport::stopped();
    default: return putgd::strings::storage::transport::network_error_error(int(error));
    }
}
class NoCookies final : public QNetworkCookieJar {
public:
    bool setCookiesFromUrl(const QList<QNetworkCookie>&, const QUrl&) override { return false; }
};

// The command that adds a certificate authority to this distribution's trust store.
QString trustCommand() {
    QFile release("/etc/os-release");
    QString ids;
    if (release.open(QIODevice::ReadOnly))
        for (const auto& line : QString::fromUtf8(release.read(64 * 1024)).split('\n'))
            if (line.startsWith("ID=") || line.startsWith("ID_LIKE=")) ids += ' ' + line.section('=', 1).remove('"').toLower();
    if (ids.contains("fedora") || ids.contains("rhel") || ids.contains("centos"))
        return QStringLiteral("sudo cp server-ca.crt /etc/pki/ca-trust/source/anchors/ && sudo update-ca-trust");
    if (ids.contains("suse")) return QStringLiteral("sudo cp server-ca.crt /etc/pki/trust/anchors/ && sudo update-ca-certificates");
    if (ids.contains("arch")) return QStringLiteral("sudo trust anchor --store server-ca.crt");
    return QStringLiteral("sudo cp server-ca.crt /usr/local/share/ca-certificates/ && sudo update-ca-certificates");
}
// Names a certificate carries, as one bounded line: they come from the server.
QString certificateName(const QStringList& names) { return names.isEmpty() ? putgd::strings::storage::dav_worker_main::an_unnamed_authority() : http::boundedMessage(putgd::strings::list(names, putgd::strings::Conjunction::None), 120); }
// Why the secure connection to `url` failed, in words that say what to do.
Error tlsError(const Reply& r, const QUrl& url) {
    QSslCertificate certificate;
    for (const auto& error : r.tls) if (!error.certificate().isNull()) { certificate = error.certificate(); break; }
    const auto fingerprint = certificate.isNull() ? QString() : QString::fromLatin1(certificate.digest(QCryptographicHash::Sha256).toHex(':')).toUpper();
    // The certificate's fingerprint, when there is one, follows as a sentence of its own.
    const auto withFingerprint = [&](const QString& message) {
        return fingerprint.isEmpty() ? message : putgd::strings::storage::common::two_sentences(message, putgd::strings::storage::dav_worker_main::tls_fingerprint(fingerprint));
    };
    QJsonObject details{{"host", url.host()}};
    if (!fingerprint.isEmpty()) details["sha256"] = fingerprint;
    QStringList kinds;
    for (const auto& error : r.tls) kinds << QString::number(int(error.error()));
    details["tlsErrors"] = kinds.join(',');
    for (const auto& error : r.tls) {
        switch (error.error()) {
        case QSslError::CertificateExpired:
            return {"webdav_tls_failed", withFingerprint(putgd::strings::storage::dav_worker_main::tls_expired(url.host(), certificate.expiryDate().toUTC().toString("yyyy-MM-dd"))), details};
        case QSslError::CertificateNotYetValid:
            return {"webdav_tls_failed", withFingerprint(putgd::strings::storage::dav_worker_main::tls_not_yet_valid(url.host(), certificate.effectiveDate().toUTC().toString("yyyy-MM-dd"))), details};
        case QSslError::HostNameMismatch: {
            auto names = certificate.subjectAlternativeNames().values(QSsl::DnsEntry);
            if (names.isEmpty()) names = certificate.subjectInfo(QSslCertificate::CommonName);
            return {"webdav_tls_failed", withFingerprint(putgd::strings::storage::dav_worker_main::tls_name_mismatch(url.host(), certificateName(names))), details};
        }
        default: break;
        }
    }
    if (!r.tls.isEmpty()) {
        auto issuer = certificate.issuerInfo(QSslCertificate::Organization);
        if (issuer.isEmpty()) issuer = certificate.issuerInfo(QSslCertificate::CommonName);
        return {"webdav_tls_failed", withFingerprint(putgd::strings::storage::dav_worker_main::tls_untrusted(url.host(), certificateName(issuer), trustCommand())), details};
    }
    return {"webdav_tls_failed", putgd::strings::storage::dav_worker_main::tls_failed(url.host()), details};
}

class Client {
public:
    Client(QString user, QString password, bool allowInsecure)
        : user_(std::move(user)), password_(std::move(password)), allowInsecure_(allowInsecure) {}
    Client(QNetworkAccessManager& shared, QString user, QString password, bool allowInsecure)
        : sharedNam_(&shared), user_(std::move(user)), password_(std::move(password)), allowInsecure_(allowInsecure) {}
    ~Client() { password_.fill(QChar('\0')); }
    bool anonymous() const { return user_.isEmpty(); }
    // One request, no redirect followed. A request carrying file data (`body` with
    // `data`) has no whole-request deadline, only the stall limit; every other one keeps
    // the deadline. `sent` hears the body bytes the transport has read.
    // `sink`, when set, takes the reply body as it arrives instead of keeping it (a download
    // that is hashed); such a GET counts as file data, with only the stall limit.
    // `stallMs` ends a request that moves no bytes for that long (zero: never, for a request the
    // server is quiet on by design, such as assembling chunks); `heartbeat`, when set, runs every
    // 20 s while the request waits, so the resident knows the helper is alive.
    Reply send(const QByteArray& verb, const QUrl& url, Headers headers, OneShot* body = nullptr, bool data = false,
               const std::function<void(qint64)>& sent = {}, int deadlineMs = requestTimeoutMs, const std::function<void(const QByteArray&)>& sink = {},
               int stallMs = stallTimeoutMs, const std::function<void()>& heartbeat = {}, qint64 downloadLimit = -1) {
        Reply out;
        if (!http::transportAllowed(url, allowInsecure_)) { out.detail = putgd::strings::storage::dav_worker_main::plain_http_is_not_allowed(); return out; }
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        request.setTransferTimeout(stallMs);
        request.setRawHeader("User-Agent", QByteArray("put.gd/") + buildVersion());
        request.setRawHeader("Accept-Encoding", "identity");
        if (!user_.isEmpty()) request.setRawHeader("Authorization", "Basic " + (user_ + ':' + password_).toUtf8().toBase64());
        for (const auto& [name, value] : headers) request.setRawHeader(name, value);
        std::unique_ptr<OneShot> empty;
        if (!body && verb != "GET" && verb != "HEAD") {
            empty = std::make_unique<OneShot>(QByteArray());
            body = empty.get();
        }
        QNetworkReply* reply = nullptr;
        auto& manager = nam();
        if (body) {
            body->open(QIODevice::ReadOnly);
            request.setHeader(QNetworkRequest::ContentLengthHeader, body->length());
            request.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
            reply = manager.sendCustomRequest(request, verb, body);
        } else reply = manager.sendCustomRequest(request, verb);
        QEventLoop loop;
        bool connected = false;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(reply, &QNetworkReply::encrypted, &loop, [&] { connected = true; });
        QObject::connect(reply, &QNetworkReply::metaDataChanged, &loop, [&] { connected = true; });
        QObject::connect(reply, &QNetworkReply::requestSent, &loop, [&] { connected = true; });
        QObject::connect(reply, &QNetworkReply::sslErrors, &loop, [&](const QList<QSslError>& errors) { out.tls = errors; });
        QObject::connect(reply, &QNetworkReply::uploadProgress, &loop, [&](qint64 bytes, qint64) { if (bytes > 0) connected = true; if (sent) sent(bytes); });
        if (downloadLimit >= 0) reply->setReadBufferSize(64 * 1024);
        qint64 received = 0;
        const auto take = [&](const QByteArray& chunk) {
            received += chunk.size();
            if (downloadLimit >= 0 && received > downloadLimit) {
                out.oversized = true;
                if (!reply->isFinished()) reply->abort();
                return;
            }
            if (sink && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) sink(chunk);
            else if (out.body.size() < maximumReplyBytes) out.body.append(chunk.left(maximumReplyBytes - out.body.size()));
        };
        QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] { take(reply->readAll()); });
        QTimer poll;
        poll.setInterval(50);
        QElapsedTimer clock, beat;
        clock.start();
        beat.start();
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (heartbeat && beat.elapsed() > 20000) { beat.restart(); heartbeat(); }
            if (out.stopped || out.deadline) return;
            if (cancelled.load()) { out.stopped = true; reply->abort(); }
            else if ((!data && clock.elapsed() > deadlineMs) || (!connected && clock.elapsed() > connectTimeoutMs)) { out.deadline = true; reply->abort(); }
        });
        poll.start();
        if (!reply->isFinished()) loop.exec();
        poll.stop();
        out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        take(reply->readAll());
        out.headers = reply->rawHeaderPairs();
        out.reached = body ? body->consumed() && connected : connected;
        if (out.stopped || out.deadline) out.status = 0;
        if (out.status == 0) {
            const auto failure = reply->error();
            const bool timedOut = !out.stopped && !out.deadline && (failure == QNetworkReply::OperationCanceledError || failure == QNetworkReply::TimeoutError);
            out.tlsFailed = !out.stopped && !out.deadline && failure == QNetworkReply::SslHandshakeFailedError;
            out.detail = out.stopped ? putgd::strings::storage::transport::cancelled() : out.deadline ? (connected ? putgd::strings::storage::transport::no_reply_in_time() : putgd::strings::storage::transport::could_not_connect_in_time())
                       : timedOut ? putgd::strings::storage::transport::the_transfer_stalled() : transportReason(failure);
            // A connection that ended under a request whose bytes were all sent may have done its work.
            if (failure == QNetworkReply::RemoteHostClosedError || failure == QNetworkReply::ContentReSendError) out.reached = out.reached || connected;
        }
        reply->deleteLater();
        return out;
    }
    Reply ocs(const QByteArray& verb, const QString& server, const QString& path, const QByteArray& form = {}) {
        QUrl url(server + path);
        QUrlQuery query(url);
        query.addQueryItem("format", "json");
        url.setQuery(query);
        Headers headers{{"OCS-APIRequest", "true"}, {"Accept", "application/json"}};
        std::unique_ptr<OneShot> body;
        if (!form.isEmpty()) {
            headers.append(qMakePair(QByteArray("Content-Type"), QByteArray("application/x-www-form-urlencoded")));
            body = std::make_unique<OneShot>(form);
        }
        return send(verb, url, headers, body.get());
    }
    // A GET as a visitor that follows up to three redirects. Every address on the way, the first
    // included, passes the custom uploader's returned-address rules against the destination's own
    // address (`origin`): no user information, this computer only when the destination is here,
    // plain HTTP only where the destination allows it, and never from HTTPS down to HTTP.
    Reply fetch(QUrl url, const QUrl& origin) {
        Reply out;
        for (int hop = 0; hop < 4; ++hop) {
            if (!http::returnedAddressProblem(url, origin).isEmpty() || !http::transportAllowed(url, allowInsecure_)) {
                out = {};
                out.detail = putgd::strings::storage::dav_worker_main::the_link_leads_to_an();
                return out;
            }
            out = send("GET", url, {});
            if (!QList<int>{301, 302, 303, 307, 308}.contains(out.status)) return out;
            const auto target = url.resolved(QUrl(out.header("location")));
            if (!target.isValid() || (url.scheme() == "https" && target.scheme() != "https")) {
                out.detail = putgd::strings::storage::dav_worker_main::the_link_redirects_to_an();
                return out;
            }
            url = target;
        }
        return out;
    }
private:
    QNetworkAccessManager& nam() {
        if (sharedNam_) return *sharedNam_;
        if (!ownedNam_) {
            ownedNam_ = std::make_unique<QNetworkAccessManager>();
            ownedNam_->setCookieJar(new NoCookies);
        }
        return *ownedNam_;
    }
    QNetworkAccessManager* sharedNam_ = nullptr;
    std::unique_ptr<QNetworkAccessManager> ownedNam_;
    QString user_, password_;
    bool allowInsecure_;
};

struct Entry { bool found = false, collection = false, malformed = false; QString etag, fileId; qint64 bytes = -1; };
QByteArray propfindBody() {
    return "<?xml version=\"1.0\"?><d:propfind xmlns:d=\"DAV:\" xmlns:oc=\"http://owncloud.org/ns\"><d:prop>"
           "<d:getetag/><d:getcontentlength/><d:resourcetype/><oc:fileid/></d:prop></d:propfind>";
}
// The first <d:response>'s properties that the server reported with 200.
Entry parsePropfind(const QByteArray& xml) {
    Entry out;
    QXmlStreamReader reader(xml);
    int responses = 0;
    QString current;
    bool inPropstat = false, collection = false;
    Entry pending;
    QString status;
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement()) {
            const auto name = reader.name();
            if (name == QLatin1String("response")) { ++responses; if (responses > 1) break; }
            else if (name == QLatin1String("propstat")) { inPropstat = true; pending = {}; collection = false; status.clear(); }
            else if (name == QLatin1String("collection") && inPropstat) collection = true;
            else if (inPropstat && (name == QLatin1String("getetag") || name == QLatin1String("getcontentlength") || name == QLatin1String("fileid") || name == QLatin1String("status"))) {
                const auto text = reader.readElementText().trimmed();
                if (name == QLatin1String("getetag")) pending.etag = text;
                else if (name == QLatin1String("getcontentlength")) pending.bytes = text.toLongLong();
                else if (name == QLatin1String("fileid")) pending.fileId = text;
                else status = text;
            }
        } else if (reader.isEndElement() && reader.name() == QLatin1String("propstat")) {
            inPropstat = false;
            if (status.contains(" 200")) {
                out.found = true;
                if (!pending.etag.isEmpty()) out.etag = pending.etag;
                if (pending.bytes >= 0) out.bytes = pending.bytes;
                if (!pending.fileId.isEmpty()) out.fileId = pending.fileId;
                out.collection = out.collection || collection;
            }
        }
    }
    out.malformed = reader.hasError() || responses == 0;
    return out;
}
// A validator If-Match can use: a strong ETag. A weak one never matches (RFC 9110, 13.1.1).
bool strongTag(const QString& etag) { return strongETag(etag); }
// Nextcloud's OC-FileId header is the file ID zero-padded and followed by the instance ID
// ("00000315oc…"); PROPFIND's oc:fileid is the number alone.
QString headerFileId(const QString& header) {
    int digits = 0;
    while (digits < header.size() && header[digits].isDigit()) ++digits;
    if (digits == 0) return {};
    return QString::number(header.left(digits).toLongLong());
}
QString isoDate(const QString& nextcloud) {
    // Nextcloud keeps the date a link stops working ("2026-12-01 00:00:00"); the link works
    // through the end of the day before. Read as UTC: the server's own zone is not reported.
    const auto date = QDate::fromString(nextcloud.left(10), "yyyy-MM-dd");
    if (!date.isValid()) return {};
    return date.startOfDay(QTimeZone::utc()).toString(Qt::ISODateWithMs);
}

// A file's bytes against an artifact: the same, different, or not known (the read failed).
enum class Content { Same, Different, Unknown };

class Worker {
public:
    Worker(QNetworkAccessManager& nam, const QJsonObject& request)
        : request_(request), destination_(Destination::fromJson(request["destination"].toObject())), provider_(destination_.providerId),
          client_(nam, request["credentials"].toObject()["user"].toString(), request["credentials"].toObject()["password"].toString(),
                  destination_.settings["allowInsecureHttp"].toBool()),
          anonymous_({}, {}, destination_.settings["allowInsecureHttp"].toBool()) {
        request_.remove("credentials");
    }
    QJsonObject run(Error& error, bool& uncertain) {
        const auto method = request_["method"].toString();
        if (!isDav(provider_)) { error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::not_a_nextcloud_webdav_destination(), {}}; return {}; }
        if (method == "signIn") return signIn(error);
        if (auto e = validateSettings(provider_, settings())) { error = e; return {}; }
        if (provider_ == nextcloudId && settings()["server"].toString().isEmpty()) { error = {"webdav_settings_invalid", putgd::strings::storage::dav_worker_main::enter_the_nextcloud_server_address(), {{"field", "server"}}}; return {}; }
        if (provider_ == webdavId && settings()["address"].toString().isEmpty()) { error = {"webdav_settings_invalid", putgd::strings::storage::dav_worker_main::enter_the_webdav_folder_address(), {{"field", "address"}}}; return {}; }
        if (method == "signOut") return signOut(error);
        if (client_.anonymous()) { error = {"credential_setup_required", provider_ == nextcloudId ? putgd::strings::storage::dav_worker_main::sign_in_to_nextcloud_first() : putgd::strings::storage::dav_worker_main::enter_the_webdav_user_password(), {}}; return {}; }
        if (method == "inspectAccount") return inspectAccount(error);
        if (method == "createFolder") return createFolder(error);
        if (method == "checkName") return checkName(error);
        if (method == "upload") return upload(error, uncertain);
        if (method == "downloadPreviewSource") return downloadPreviewSource(error);
        if (method == "stat") return stat(error);
        if (method == "reconcile") return reconcile(error);
        if (method == "remove") return remove(error, uncertain);
        if (method == "share") {
            // A recorded share confirmed gone is forgotten whatever the step's outcome, an uncertain
            // create included; a replacement this step checkpointed stays (the resident checks).
            auto out = share(error, uncertain);
            if (shareIdGone_ && !out.contains("forgetShareId")) out["forgetShareId"] = request_["progress"].toObject()["shareId"];
            return out;
        }
        if (method == "abandon") return abandon(error);
        if (method == "testDestination") return testDestination(error);
        error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::unsupported_webdav_worker_method(), {}};
        return {};
    }
private:
    QJsonObject request_;
    Destination destination_;
    QString provider_;
    Client client_, anonymous_;
    QString userId_;
    QJsonObject account_, capabilities_;
    bool shareIdGone_ = false; // the recorded share ID was confirmed gone in this request
    QJsonObject settings() const { return destination_.settings; }
    bool nextcloud() const { return provider_ == nextcloudId; }
    QString server() const { return settings()["server"].toString(); }
    QUrl origin() const { return QUrl(nextcloud() ? server() + "/" : settings()["address"].toString()); }
    QUrl folder() const { return folderUrl(settings(), provider_, userId_); }
    QUrl file(const QString& name) const { return fileUrl(settings(), provider_, userId_, name); }
    // The path of a file below the user's files, as the OCS Share API names it.
    QString sharePath(const QString& name) const {
        const auto folder = settings()["folder"].toString();
        return "/" + (folder.isEmpty() ? name : folder + "/" + name);
    }
    void progress(const QString& phase, qint64 sent, qint64 total) { stdio.progress(phase, sent, total); }

    // What a failed request means to the user, in put.gd's own words: a server's reply text is
    // never shown, kept or logged; its status codes are, as details.
    Error failure(const Reply& r, const QUrl& url, const QString& stage) {
        Error e;
        if (r.status == 0) {
            if (!r.tls.isEmpty() || r.tlsFailed) e = tlsError(r, url);
            else if (r.stopped) e = stoppedError();
            else if (!http::transportAllowed(url, settings()["allowInsecureHttp"].toBool()))
                e = {"webdav_plain_http_refused", putgd::strings::storage::dav_worker_main::plain_http_addresses_on_other(), {}};
            else e = {"webdav_unreachable", putgd::strings::storage::dav_worker_main::unreachable(url.host(), r.detail), {}};
        } else if (r.status == 401) {
            e = nextcloud() ? Error{"webdav_auth_failed", putgd::strings::storage::dav_worker_main::nextcloud_rejected_the_saved_app(), {}}
                            : Error{"webdav_auth_failed", putgd::strings::storage::dav_worker_main::the_webdav_server_rejected_the(), {}};
        } else if (r.status == 403) e = {"webdav_forbidden", (nextcloud() ? putgd::strings::storage::dav_worker_main::forbidden_nextcloud() : putgd::strings::storage::dav_worker_main::forbidden_webdav()), {}};
        else if (r.status == 507) e = quotaError();
        else if (r.status == 413) e = {"webdav_too_large", (nextcloud() ? putgd::strings::storage::dav_worker_main::too_large_nextcloud() : putgd::strings::storage::dav_worker_main::too_large_webdav()), {}};
        else if (r.status == 429) e = {"webdav_rate_limited", (nextcloud() ? putgd::strings::storage::dav_worker_main::rate_limited_nextcloud() : putgd::strings::storage::dav_worker_main::rate_limited_webdav()), {}};
        else if (r.status == 423) e = {"webdav_locked", (nextcloud() ? putgd::strings::storage::dav_worker_main::locked_nextcloud() : putgd::strings::storage::dav_worker_main::locked_webdav()), {}};
        else if (r.status >= 500) e = {"webdav_server_error", (nextcloud() ? putgd::strings::storage::dav_worker_main::server_error_nextcloud(r.status) : putgd::strings::storage::dav_worker_main::server_error_webdav(r.status)), {}};
        else e = {"webdav_failed", (nextcloud() ? putgd::strings::storage::dav_worker_main::returned_status_nextcloud(r.status) : putgd::strings::storage::dav_worker_main::returned_status_webdav(r.status)), {}};
        e.details["requestStage"] = stage;
        if (r.status) e.details["httpStatus"] = r.status;
        if (const auto code = r.ocs()["meta"].toObject().value("statuscode"); code.isDouble()) e.details["ocsStatus"] = code.toInt();
        return e;
    }
    Error quotaError() {
        Error e{"webdav_quota", (nextcloud() ? putgd::strings::storage::dav_worker_main::quota_nextcloud() : putgd::strings::storage::dav_worker_main::quota_webdav()), {}};
        if (nextcloud() && !userId_.isEmpty()) {
            // The account's own record carries its quota; /cloud/user may not.
            auto quota = account_["quota"].toObject();
            if (quota.isEmpty()) {
                const auto r = client_.ocs("GET", server(), "/ocs/v2.php/cloud/users/" + QString::fromLatin1(QUrl::toPercentEncoding(userId_)));
                if (r.ok()) quota = r.data().toObject()["quota"].toObject();
            }
            const auto free = qint64(quota["free"].toDouble(-1)), total = qint64(quota["quota"].toDouble(quota["total"].toDouble(-1)));
            const auto used = qint64(quota["used"].toDouble(-1));
            const auto size = [](qint64 bytes) { return ByteSize::localized(bytes, 1, QLocale::c()); };
            if (free > 0)
                e.message = total > 0 ? putgd::strings::storage::dav_worker_main::quota_left_of_total(size(free), size(total))
                                      : putgd::strings::storage::dav_worker_main::quota_left(size(free));
            else if (total > 0 && used >= 0)
                e.message = putgd::strings::storage::dav_worker_main::quota_used(size(used), size(total));
        }
        return e;
    }
    bool uncertainAfter(const Reply& r) const { return (r.status == 0 && r.reached) || (r.status >= 500 && r.reached); }
    Error signInAgain() const {
        return {"credential_setup_required", nextcloud() ? putgd::strings::storage::dav_worker_main::app_password_belongs_to_a()
                                                         : putgd::strings::storage::dav_worker_main::these_credentials_were_saved_a(), {}};
    }

    // Nextcloud: the account behind the app password (its DAV user is the OCS id, not the login
    // name). It must be the account the credentials were bound to at sign-in.
    Error resolveAccount() {
        if (!nextcloud() || !userId_.isEmpty()) return {};
        const auto r = client_.ocs("GET", server(), "/ocs/v2.php/cloud/user");
        if (r.status == 404 || (r.ok() && r.ocs().isEmpty())) return notNextcloud(r);
        if (!r.ok()) return failure(r, QUrl(server()), "account");
        account_ = r.data().toObject();
        const auto id = account_["id"].toString();
        if (id.isEmpty()) return notNextcloud(r);
        const auto bound = request_["binding"].toObject()["userId"].toString();
        if (!bound.isEmpty() && bound != id) return signInAgain();
        userId_ = id;
        return {};
    }
    Error notNextcloud(const Reply& r) {
        return {"nextcloud_not_found", putgd::strings::storage::dav_worker_main::not_nextcloud(server()), {{"httpStatus", r.status}}};
    }
    // Capabilities that couldn't be read leave the link rules unknown; only a confirmed "off" refuses.
    void loadCapabilities() {
        if (!capabilities_.isEmpty()) return;
        const auto r = client_.ocs("GET", server(), "/ocs/v2.php/cloud/capabilities");
        if (r.ok()) capabilities_ = r.data().toObject();
    }
    QJsonObject sharing() const { return capabilities_["capabilities"].toObject()["files_sharing"].toObject(); }
    // 1 public links on, 0 off, -1 not known.
    int linkState() const {
        if (!capabilities_["capabilities"].isObject()) return -1;
        const auto s = sharing();
        if (s.isEmpty()) return -1; // missing or malformed: not known
        if (s["api_enabled"].isBool() && !s["api_enabled"].toBool()) return 0;
        const auto enabled = s["public"].toObject().value("enabled");
        return enabled.isBool() ? (enabled.toBool() ? 1 : 0) : -1;
    }
    bool passwordEnforced() const {
        const auto password = sharing()["public"].toObject()["password"].toObject();
        return password["enforced"].toBool() || password["enforced_for"].toObject()["read_only"].toBool();
    }
    // Days a link may last when the administrator enforces an expiry; zero when not enforced.
    int enforcedDays() const {
        const auto expiry = sharing()["public"].toObject()["expire_date"].toObject();
        return expiry["enforced"].toBool() ? qMax(1, expiry["days"].toInt(7)) : 0;
    }
    Error sharingDisabled() const {
        return {"nextcloud_sharing_disabled", putgd::strings::storage::dav_worker_main::links_are_turned_off_on(), {}};
    }
    Error passwordRequired() const {
        return {"nextcloud_share_password_required", putgd::strings::storage::dav_worker_main::nextcloud_server_a_password_on(), {}};
    }
    // Test upload and link's share step left no link: what it answered, in words.
    static QString shareMissing(const QJsonValue& status) {
        const auto value = status.toString();
        if (!status.isString()) return putgd::strings::storage::dav_worker_main::share_missing_no_answer();
        if (value == "private") return putgd::strings::storage::dav_worker_main::share_missing_private();
        if (value == "changed") return putgd::strings::storage::dav_worker_main::share_missing_changed();
        if (value == "unknown") return putgd::strings::storage::dav_worker_main::share_missing_unknown();
        if (value == "failed") return putgd::strings::storage::dav_worker_main::share_missing_failed();
        return putgd::strings::storage::dav_worker_main::share_missing_status(value);
    }
    // The test file stayed on the server: why, in words.
    static QString testFileLeft(const QString& name, const QJsonValue& status) {
        const auto value = status.toString();
        if (!status.isString() || value == "unknown") return putgd::strings::storage::dav_worker_main::test_file_left_unknown(name);
        if (value == "changed") return putgd::strings::storage::dav_worker_main::test_file_left_changed(name);
        if (value == "failed") return putgd::strings::storage::dav_worker_main::test_file_left_failed(name);
        return putgd::strings::storage::dav_worker_main::test_file_left_status(name, value);
    }
    QJsonObject accountJson() const {
        QJsonObject out{{"userId", userId_}, {"accountName", http::boundedMessage(account_["display-name"].toString(account_["displayname"].toString(userId_)), 200)}};
        if (linkState() >= 0) {
            out["sharing"] = linkState() == 1;
            out["sharePasswordEnforced"] = passwordEnforced();
            out["shareExpiryDays"] = enforcedDays();
        }
        const auto quota = account_["quota"].toObject();
        if (quota["free"].toDouble(-1) >= 0) out["freeBytes"] = quota["free"].toDouble();
        return out;
    }

    Reply propfind(const QUrl& url) {
        OneShot body(propfindBody());
        return client_.send("PROPFIND", url, {{"Depth", "0"}, {"Content-Type", "application/xml; charset=utf-8"}}, &body);
    }
    // The Nextcloud folder, created segment by segment when missing: it is in the user's own files.
    Error ensureFolder(bool* created = nullptr) {
        if (created) *created = false;
        const auto probe = propfind(folder());
        if (probe.status == 207) return {};
        if (probe.status != 404 && probe.status != 409) return failure(probe, folder(), "folder");
        if (!nextcloud()) return folderMissing();
        auto url = folderUrl(QJsonObject{{"server", server()}, {"folder", ""}}, provider_, userId_).toString(QUrl::FullyEncoded);
        for (const auto& segment : settings()["folder"].toString().split('/', Qt::SkipEmptyParts)) {
            url += QString::fromLatin1(QUrl::toPercentEncoding(segment)) + "/";
            const auto made = client_.send("MKCOL", QUrl(url, QUrl::StrictMode), {});
            if (made.status == 201 || made.status == 405) continue; // 405: it exists
            return failure(made, QUrl(url), "folder");
        }
        if (created) *created = true;
        return {};
    }
    Error folderMissing() const {
        return {"webdav_folder_missing", putgd::strings::storage::dav_worker_main::folder_missing(settings()["address"].toString()), {{"createFolder", true}}};
    }
    QJsonObject createFolder(Error& error) {
        if (nextcloud()) {
            if ((error = resolveAccount())) return {};
            bool created = false;
            error = ensureFolder(&created);
            return {{"created", created}};
        }
        const auto probe = propfind(folder());
        if (probe.status == 207) return {{"created", false}};
        const auto made = client_.send("MKCOL", folder(), {});
        if (made.status == 201) return {{"created", true}};
        if (made.status == 409) { error = {"webdav_folder_missing", putgd::strings::storage::dav_worker_main::the_webdav_server_cant_create(), {}}; return {}; }
        error = failure(made, folder(), "create_folder");
        return {};
    }

    QJsonObject inspectAccount(Error& error) {
        if (!nextcloud()) {
            const auto probe = propfind(folder());
            if (probe.status == 207) return {{"folder", "present"}};
            error = probe.status == 404 || probe.status == 409 ? folderMissing() : failure(probe, folder(), "folder");
            return {};
        }
        if ((error = resolveAccount())) return {};
        loadCapabilities();
        return accountJson();
    }

    // What names a file put.gd may write: the name, and for Nextcloud the account; the canonical
    // DAV address they make is the target uploads and deletions serialize on.
    QJsonObject reference(const QString& name) const {
        QJsonObject out{{"schemaVersion", 1}, {"name", name}, {"target", canonicalUrl(file(name))}};
        if (nextcloud()) { out["userId"] = userId_; out["path"] = sharePath(name); }
        return out;
    }
    // A name check's or receipt's reference belongs to this account and DAV target, or nothing is
    // written or claimed under it.
    bool referenceMatches(const QJsonObject& reference, const QString& name) const {
        if (reference.contains("target") && reference["target"].toString() != canonicalUrl(file(name))) return false;
        if (nextcloud() && reference.contains("userId") && reference["userId"].toString() != userId_) return false;
        return true;
    }
    QJsonObject checkName(Error& error) {
        const auto name = request_["candidate"].toString();
        if (name.isEmpty() || name.toUtf8().size() > maximumNameBytes || name.contains('/')) { error = {"webdav_name_invalid", putgd::strings::storage::dav_worker_main::the_file_name_is_empty(), {}}; return {{"status", "inconclusive"}}; }
        if ((error = resolveAccount())) return {{"status", "inconclusive"}};
        const auto r = propfind(file(name));
        if (r.status == 404 || r.status == 409) return {{"status", "absent"}, {"objectReference", reference(name)}};
        if (r.status == 207) {
            // Present only on a readable answer that shows the file; anything else is not known.
            const auto entry = parsePropfind(r.body);
            if (entry.malformed || !entry.found) { error = {"webdav_protocol", (nextcloud() ? putgd::strings::storage::dav_worker_main::unreadable_check_name_nextcloud() : putgd::strings::storage::dav_worker_main::unreadable_check_name_webdav()), {{"requestStage", "check_name"}}}; return {{"status", "inconclusive"}}; }
            return {{"status", "present"}, {"objectReference", reference(name)}, {"concurrencyToken", entry.etag}};
        }
        error = failure(r, file(name), "check_name");
        return {{"status", "inconclusive"}};
    }

    // The receipt of a file put.gd wrote. Its identity is what the write itself returned: the
    // ETag (and Nextcloud's file ID) of the PUT or MOVE reply. A server whose write returns no
    // strong ETag (Apache returns none) is asked once the file's ETag is strong, and the bytes
    // at that ETag are read back and compared; only then is that ETag the file's. Without a
    // confirmed identity the receipt has no concurrency token: History can't delete it and
    // Nextcloud makes no link for it, with the reason recorded.
    // `verified`: an entry whose strong ETag a recovery has already confirmed by reading the bytes
    // back at it (any size); its identity is used as it is.
    QJsonObject storedReceipt(const QUrl& target, const Reply& write, const QString& name, const Artifact& artifact, const Entry* verified = nullptr) {
        auto out = reference(name);
        out["bytes"] = double(artifact.bytes);
        out["sha256"] = artifact.sha256;
        const auto writeTag = write.header("etag").isEmpty() ? write.header("oc-etag") : write.header("etag");
        QString etag, fileId = headerFileId(write.header("oc-fileid"));
        if (verified && strongTag(verified->etag)) {
            etag = verified->etag;
            if (fileId.isEmpty()) fileId = verified->fileId;
        } else if (strongTag(writeTag)) {
            etag = writeTag;
            if (fileId.isEmpty()) {
                const auto entry = stored(target);
                if (entry.etag == writeTag) fileId = entry.fileId;
            }
        } else {
            Entry entry;
            for (int attempt = 0; attempt < 8 && !cancelled.load(); ++attempt) {
                entry = stored(target);
                if (!entry.found || strongTag(entry.etag)) break;
                QThread::msleep(300);
            }
            if (entry.found && strongTag(entry.etag) && entry.bytes == artifact.bytes && artifact.bytes <= 256LL * 1024 * 1024 &&
                sameContent(target, artifact, entry.etag) == Content::Same) {
                etag = entry.etag;
                if (fileId.isEmpty()) fileId = entry.fileId;
            }
        }
        if (!fileId.isEmpty()) out["fileId"] = fileId;
        if (!etag.isEmpty()) out["etag"] = etag;
        else out["identity"] = "unconfirmed";
        StorageReceipt receipt;
        receipt.destination = destination_;
        receipt.objectReference = out;
        receipt.concurrencyToken = etag;
        receipt.publicationId = request_["publicationId"].toString();
        if (!nextcloud()) receipt.directUrl = webdavLink(settings(), name);
        return receipt.toJson();
    }
    Entry stored(const QUrl& url) {
        const auto r = propfind(url);
        return r.status == 207 ? parsePropfind(r.body) : Entry{};
    }

    QJsonObject upload(Error& error, bool& uncertain) {
        uncertain = false;
        const auto artifact = Artifact::fromJson(request_["artifact"].toObject());
        const auto name = request_["candidate"].toString();
        if (request_["condition"].toString() != "absent") { error = {"unsupported_capability", putgd::strings::storage::dav_provider::replace_unsupported(nextcloud() ? QStringLiteral("Nextcloud") : QStringLiteral("WebDAV")), {}}; return {{"status", "failed"}}; }
        if (name.isEmpty() || name.toUtf8().size() > maximumNameBytes || name.contains('/')) { error = {"webdav_name_invalid", putgd::strings::storage::dav_worker_main::the_file_name_is_empty(), {}}; return {{"status", "failed"}}; }
        progress("preparing", 0, artifact.bytes);
        if ((error = resolveAccount())) return {{"status", "failed"}};
        if (!referenceMatches(request_["objectReference"].toObject(), name)) { error = signInAgain(); return {{"status", "failed"}}; }
        if (nextcloud()) {
            // The only refusal before the upload: links confirmed off, so no link could follow.
            loadCapabilities();
            if (linkState() == 0) { error = sharingDisabled(); return {{"status", "failed"}}; }
        }
        if ((error = ensureFolder())) return {{"status", "failed"}};
        // Chunk folders an earlier attempt journaled are removed first; any that remain stay
        // in the journal, so a later cleanup still finds them.
        QStringList earlier;
        const auto old = request_["resume"].toObject();
        for (const auto& value : old["earlier"].toArray()) earlier.append(value.toString());
        if (old["uploadId"].isString()) earlier.append(old["uploadId"].toString());
        QStringList left;
        for (const auto& id : std::as_const(earlier)) if (!dropChunks(id)) left.append(id);
        const auto threshold = qint64(request_["chunkThresholdBytes"].toDouble(double(chunkThresholdBytes)));
        if (nextcloud() && artifact.bytes > threshold) return chunked(artifact, name, left, error, uncertain);
        if (!left.isEmpty() && checkpoint({{"schemaVersion", 1}, {"earlier", QJsonArray::fromStringList(left)}})) left.clear();
        else if (left.isEmpty() && !earlier.isEmpty()) checkpoint({});
        const auto target = file(name);
        OneShot body(artifact.path, 0, artifact.bytes);
        const auto total = artifact.bytes;
        const auto r = client_.send("PUT", target, {{"If-None-Match", "*"}, {"Content-Type", artifact.mime.isEmpty() ? QByteArray("application/octet-stream") : artifact.mime.toUtf8()}},
                                    &body, true, [total](qint64 sent) { stdio.progress("uploading", sent, total); });
        // A definite 412 is someone else's file at the name: a collision, never reconciled into ours.
        if (r.status == 412) return {{"status", "collision"}};
        if (!r.ok()) {
            if (r.status == 404 || r.status == 409) { error = nextcloud() ? recoveryError("webdav_folder_missing", putgd::strings::storage::dav_worker_main::the_nextcloud_folder_disappeared_during(), strings::storage::recovery::recreate_folder(), {}) : folderMissing(); return {{"status", "failed"}}; }
            error = failure(r, target, "upload");
            uncertain = uncertainAfter(r);
            return {{"status", uncertain ? "unknown" : "failed"}};
        }
        progress("finalizing", total, total);
        return {{"status", "uploaded"}, {"receipt", storedReceipt(target, r, name, artifact)}};
    }
    QUrl chunkFolder(const QString& id) const {
        return QUrl(server() + "/remote.php/dav/uploads/" + QString::fromLatin1(QUrl::toPercentEncoding(userId_)) + "/" + QString::fromLatin1(QUrl::toPercentEncoding(id)) + "/", QUrl::StrictMode);
    }
    // Removes an upload's chunk folder: true once it is confirmed gone (deleted, or not there).
    bool dropChunks(const QString& id) {
        if (!id.startsWith("putgd-") || resolveAccount()) return false;
        const auto r = client_.send("DELETE", chunkFolder(id), {});
        // A 207 multistatus names what wasn't deleted: any failed member means not confirmed.
        if (r.status == 207) {
            QXmlStreamReader reader(r.body);
            bool any = false;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isStartElement() && reader.name() == QLatin1String("status")) {
                    any = true;
                    // The status line's code: "HTTP/1.1 423 Locked" → 423.
                    static const QRegularExpression line(QStringLiteral("^\\s*HTTP/\\d(?:\\.\\d)?\\s+(\\d{3})\\b"));
                    const auto match = line.match(reader.readElementText());
                    const int code = match.hasMatch() ? match.captured(1).toInt() : 0;
                    if (!((code >= 200 && code < 300) || code == 404)) return false;
                }
            }
            if (!any || reader.hasError()) return false;
            // A multistatus speaks for its members, not the folder: gone only once the folder is.
            return propfind(chunkFolder(id)).status == 404;
        }
        return r.ok() || r.status == 404;
    }
    // The journal of a chunked upload: its chunk folder, and earlier ones not yet removed.
    Error journal(const QString& id, const QStringList& earlier) {
        QJsonObject value{{"schemaVersion", 1}};
        if (!id.isEmpty()) value["uploadId"] = id;
        if (!earlier.isEmpty()) value["earlier"] = QJsonArray::fromStringList(earlier);
        return checkpoint(value.size() > 1 ? value : QJsonObject{});
    }
    // Ends a chunked upload that won't finish: its folder is removed, and the journal forgets it
    // only once that is confirmed.
    void abandonChunks(const QString& id, const QStringList& earlier) {
        journal(dropChunks(id) ? QString() : id, earlier);
    }
    // Nextcloud chunked upload v2: a folder of chunks, then a MOVE that assembles them. The
    // journal names the chunk folder before it exists, so a failed upload's chunks are removed.
    QJsonObject chunked(const Artifact& artifact, const QString& name, const QStringList& earlier, Error& error, bool& uncertain) {
        const auto target = file(name);
        const auto destinationHeader = target.toString(QUrl::FullyEncoded).toUtf8();
        const auto id = "putgd-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto part = qint64(request_["chunkBytes"].toDouble(double(chunkBytes)));
        part = qMax(part, qMax(minimumChunkBytes, (artifact.bytes + maximumChunks - 1) / maximumChunks));
        if (auto e = journal(id, earlier)) { error = e; return {{"status", "failed"}}; }
        const auto folderUrl = chunkFolder(id);
        const auto made = client_.send("MKCOL", folderUrl, {{"Destination", destinationHeader}});
        if (made.status != 201) { error = failure(made, folderUrl, "chunk_start"); abandonChunks(id, earlier); return {{"status", "failed"}}; }
        const QByteArray totalHeader = QByteArray::number(artifact.bytes);
        qint64 done = 0;
        const auto total = artifact.bytes;
        for (int index = 1; done < total; ++index) {
            if (cancelled.load()) { error = stoppedError(); abandonChunks(id, earlier); return {{"status", "failed"}}; }
            const auto length = qMin(part, total - done);
            OneShot body(artifact.path, done, length);
            const auto url = QUrl(folderUrl.toString(QUrl::FullyEncoded) + QString("%1").arg(index, 5, 10, QChar('0')), QUrl::StrictMode);
            const auto base = done;
            const auto r = client_.send("PUT", url, {{"Destination", destinationHeader}, {"OC-Total-Length", totalHeader}}, &body, true,
                                        [base, total](qint64 sent) { stdio.progress("uploading", base + sent, total); });
            if (!r.ok()) {
                // A failed chunk changed nothing visible: the file appears only at the MOVE.
                error = failure(r, url, "chunk");
                abandonChunks(id, earlier);
                return {{"status", "failed"}};
            }
            done += length;
        }
        progress("finalizing", total, total);
        // Assembly keeps the server quiet for as long as it takes: no stall limit, a deadline of its
        // own, and a heartbeat so the resident knows the helper is alive. Overwrite: F keeps it
        // from replacing a file that appeared meanwhile.
        const auto assembled = client_.send("MOVE", QUrl(folderUrl.toString(QUrl::FullyEncoded) + ".file", QUrl::StrictMode),
                                            {{"Destination", destinationHeader}, {"Overwrite", "F"}, {"OC-Total-Length", totalHeader}}, nullptr, false, {},
                                            moveTimeoutMs, {}, 0, [total] { stdio.progress("finalizing", total, total); });
        // A definite 412 is a collision, never reconciled into ownership.
        if (assembled.status == 412) { abandonChunks(id, earlier); return {{"status", "collision"}}; }
        if (assembled.ok()) {
            journal({}, earlier);
            return {{"status", "uploaded"}, {"receipt", storedReceipt(target, assembled, name, artifact)}};
        }
        // No answer to the MOVE: the file may be assembled. It is ours only when it has this size
        // and its bytes are confirmed; a probe that fails leaves the outcome unknown.
        if (assembled.status == 0 || assembled.status >= 500) {
            for (int attempt = 0; attempt < 6 && !cancelled.load(); ++attempt) {
                const auto r = propfind(target);
                if (r.status == 207) {
                    const auto entry = parsePropfind(r.body);
                    if (entry.found && entry.bytes == total && strongTag(entry.etag)) {
                        const auto content = sameContent(target, artifact, entry.etag);
                        if (content == Content::Same) {
                            journal(dropChunks(id) ? QString() : id, earlier);
                            auto receipt = StorageReceipt::fromJson(storedReceipt(target, Reply{}, name, artifact, &entry));
                            return {{"status", "uploaded"}, {"receipt", receipt.toJson()}};
                        }
                        if (content == Content::Unknown) break;
                    }
                } else if (r.status != 404) break;
                QThread::msleep(5000);
                progress("finalizing", total, total);
            }
            error = failure(assembled, target, "chunk_assemble");
            uncertain = true;
            return {{"status", "unknown"}};
        }
        error = failure(assembled, target, "chunk_assemble");
        abandonChunks(id, earlier);
        return {{"status", "failed"}};
    }
    // Whether the file at `url` holds exactly the artifact's bytes (read, hashed, never kept). With
    // `etag`, the read is of that version only (If-Match).
    Content sameContent(const QUrl& url, const Artifact& artifact, const QString& etag = {}) {
        QCryptographicHash hash(QCryptographicHash::Sha256);
        qint64 bytes = 0;
        Headers headers;
        if (!etag.isEmpty()) headers.append(qMakePair(QByteArray("If-Match"), etag.toUtf8()));
        const auto r = client_.send("GET", url, headers, nullptr, true, {}, requestTimeoutMs, [&](const QByteArray& chunk) { hash.addData(chunk); bytes += chunk.size(); });
        if (r.status == 412) return Content::Different;
        if (r.status != 200) return Content::Unknown;
        return bytes == artifact.bytes && QString::fromLatin1(hash.result().toHex()) == artifact.sha256 ? Content::Same : Content::Different;
    }
    // own: the recorded file is still there with its recorded ETag, size, file ID and target.
    QString identity(const StorageReceipt& expected, Error& error, Entry* entry = nullptr) {
        if ((error = resolveAccount())) return "unknown";
        const auto name = expected.objectReference["name"].toString();
        const auto target = expected.objectReference["target"].toString();
        if ((!target.isEmpty() && target != canonicalUrl(file(name))) ||
            (nextcloud() && expected.objectReference.contains("userId") && expected.objectReference["userId"].toString() != userId_)) {
            error = signInAgain();
            return "unknown";
        }
        if (expected.concurrencyToken.isEmpty()) {
            error = {"unsupported_capability", (nextcloud() ? putgd::strings::storage::dav_worker_main::no_etag_nextcloud() : putgd::strings::storage::dav_worker_main::no_etag_webdav()), {{"reason", "identity_unconfirmed"}}};
            return "unknown";
        }
        const auto r = propfind(file(name));
        if (r.status == 404) return "missing";
        if (r.status != 207) { error = failure(r, file(name), "stat"); return "unknown"; }
        const auto found = parsePropfind(r.body);
        if (found.malformed || !found.found) { error = {"webdav_protocol", (nextcloud() ? putgd::strings::storage::dav_worker_main::unreadable_nextcloud() : putgd::strings::storage::dav_worker_main::unreadable_webdav()), {{"requestStage", "stat"}}}; return "unknown"; }
        if (entry) *entry = found;
        const auto fileId = expected.objectReference["fileId"].toString();
        if (!fileId.isEmpty() && !found.fileId.isEmpty() && fileId != found.fileId) return "foreign";
        const auto bytes = qint64(expected.objectReference["bytes"].toDouble(-1));
        if (bytes >= 0 && found.bytes >= 0 && found.bytes != bytes) return "foreign";
        // The ETag exactly as recorded: weak and strong are never taken as equal.
        return found.etag == expected.concurrencyToken ? "own" : "foreign";
    }
    QJsonObject downloadPreviewSource(Error& error) {
        const auto expected = StorageReceipt::fromJson(request_["receipt"].toObject());
        const auto target = Artifact::fromJson(request_["artifact"].toObject());
        Entry entry;
        if (target.bytes <= 0 || target.bytes > 32 * 1024 * 1024 || !strongTag(expected.concurrencyToken) ||
            identity(expected, error, &entry) != "own" || entry.bytes != target.bytes) return {};
        QFile output(target.path);
        if (!output.open(QIODevice::NewOnly | QIODevice::WriteOnly, QFile::ReadOwner | QFile::WriteOwner)) return {};
        const auto url = file(expected.objectReference["name"].toString());
        const auto r = client_.send("GET", url, {{"If-Match", expected.concurrencyToken.toUtf8()}}, nullptr, false, {}, requestTimeoutMs,
            [&](const QByteArray& chunk) { output.write(chunk); }, stallTimeoutMs, {}, target.bytes);
        if (r.oversized) return {};
        if (r.status != 200) { error = failure(r, url, "stat"); return {}; }
        if (!output.flush() || output.size() != target.bytes) return {};
        return {{"status", "downloaded"}};
    }
    QJsonObject stat(Error& error) {
        const auto expected = StorageReceipt::fromJson(request_["receipt"].toObject());
        const auto status = identity(expected, error);
        return status == "own" ? QJsonObject{{"status", "own"}, {"receipt", expected.toJson()}} : QJsonObject{{"status", status}};
    }
    QJsonObject reconcile(Error& error) {
        const auto artifact = Artifact::fromJson(request_["artifact"].toObject());
        const auto name = request_["objectReference"].toObject()["name"].toString(request_["candidate"].toString());
        if ((error = resolveAccount())) return {{"status", "unknown"}};
        if (!referenceMatches(request_["objectReference"].toObject(), name)) { error = signInAgain(); return {{"status", "unknown"}}; }
        const auto target = file(name);
        const auto r = propfind(target);
        if (r.status == 404 || r.status == 409) return {{"status", "missing"}};
        if (r.status != 207) { error = failure(r, target, "reconcile"); return {{"status", "unknown"}}; }
        const auto entry = parsePropfind(r.body);
        if (entry.malformed || !entry.found) return {{"status", "unknown"}};
        if (entry.bytes != artifact.bytes) return {{"status", "foreign"}};
        const auto content = sameContent(target, artifact, strongTag(entry.etag) ? entry.etag : QString());
        if (content == Content::Unknown) return {{"status", "unknown"}};
        if (content == Content::Different) return {{"status", "foreign"}};
        // Read back at its strong ETag: that ETag is confirmed, whatever the file's size.
        return {{"status", "own"}, {"receipt", storedReceipt(target, Reply{}, name, artifact, strongTag(entry.etag) ? &entry : nullptr)}};
    }
    QJsonObject remove(Error& error, bool& uncertain) {
        const auto expected = StorageReceipt::fromJson(request_["receipt"].toObject());
        auto progress = request_["progress"].toObject();
        const auto target = expected.toJson();
        if (progress.contains("target") && progress["target"].toObject() != target) return {{"status", "changed"}, {"progress", progress}};
        progress["schemaVersion"] = 1;
        progress["target"] = target;
        const auto previous = progress.value("phase");
        if (previous.toString() == "done") return {{"status", "removed"}, {"progress", progress}};
        const auto finish = [&](const QString& status) {
            progress["phase"] = "done";
            if (auto e = checkpoint(progress)) { error = e; return QJsonObject{{"status", "unknown"}, {"progress", progress}}; }
            return QJsonObject{{"status", status}, {"progress", progress}};
        };
        if (!strongTag(expected.concurrencyToken)) {
            error = {"unsupported_capability", (nextcloud() ? putgd::strings::storage::dav_worker_main::no_usable_etag_nextcloud() : putgd::strings::storage::dav_worker_main::no_usable_etag_webdav()), {{"reason", "no_validator"}}};
            return {{"status", "failed"}, {"progress", progress}};
        }
        const auto status = identity(expected, error);
        if (status == "missing") return finish(previous.toString() == "delete_intent" ? "removed" : "missing");
        if (status == "foreign") return {{"status", "changed"}, {"progress", progress}};
        if (status != "own") return {{"status", "unknown"}, {"progress", progress}};
        if (cancelled.load()) { error = stoppedError(); return {{"status", "failed"}, {"progress", progress}}; }
        progress["phase"] = "delete_intent";
        if (auto e = checkpoint(progress)) { error = e; progress["phase"] = previous; return {{"status", "failed"}, {"progress", progress}}; }
        const auto url = file(expected.objectReference["name"].toString());
        // The recorded ETag as recorded; the server's 412 is the answer: the file changed.
        const auto r = client_.send("DELETE", url, {{"If-Match", expected.concurrencyToken.toUtf8()}});
        if (r.ok()) return finish("removed");
        if (r.status == 412) return {{"status", "changed"}, {"progress", progress}};
        if (r.status == 404) return finish("removed");
        error = failure(r, url, "delete");
        uncertain = r.status == 0 || r.status >= 500;
        return {{"status", uncertain ? "unknown" : "failed"}, {"progress", progress}};
    }
    QJsonObject abandon(Error& error) {
        const auto journal = request_["journal"].toObject();
        QStringList left;
        QStringList ids;
        for (const auto& value : journal["earlier"].toArray()) ids.append(value.toString());
        if (journal["uploadId"].isString()) ids.append(journal["uploadId"].toString());
        for (const auto& id : std::as_const(ids)) if (!dropChunks(id)) left.append(id);
        if (!left.isEmpty())
            error = {"webdav_cleanup_failed", putgd::strings::storage::dav_worker_main::couldnt_remove_the_unfinished_upload(), {{"remaining", left.size()}}};
        return {};
    }

    // Shares: put.gd's own link share of this upload carries a label naming the upload, so an
    // inspection, a Finish share link or a revoke finds that share and no other: a link someone
    // made by hand, or another app's, is never taken for put.gd's.
    QString shareLabel(const StorageReceipt& receipt) const { return "put.gd " + receipt.publicationId; }
    // A public, read-only link share of exactly this file, without a password.
    bool publicReadOnly(const QJsonObject& share, const StorageReceipt& receipt) const {
        const auto fileId = receipt.objectReference["fileId"].toString();
        const auto source = share["item_source"].toVariant().toString();
        // Read only: no create, update or delete (Nextcloud may add the reshare bit, 16).
        return share["share_type"].toInt(-1) == 3 && (share["permissions"].toInt(-1) & 15) == 1 && !share["token"].toString().isEmpty() &&
               share["password"].toString().isEmpty() && !fileId.isEmpty() && source == fileId;
    }
    // put.gd's share of this upload: by the share ID this step journaled, else by the recorded
    // link's token, else by its label, which must match exactly one share. Empty when there is
    // none; nullopt (with `error`) when it can't be told: two labelled shares are never guessed.
    std::optional<QJsonObject> ownShare(const QString& path, const StorageReceipt& receipt, Error& error) {
        const auto progress = request_["progress"].toObject();
        const auto recordedId = progress["shareId"].toString();
        if (!recordedId.isEmpty()) {
            const auto r = client_.ocs("GET", server(), "/ocs/v2.php/apps/files_sharing/api/v1/shares/" + QString::fromLatin1(QUrl::toPercentEncoding(recordedId)));
            // Gone (404, or not among the shares named): forgotten, and none is put.gd's.
            if (r.status == 404) { shareIdGone_ = true; return QJsonObject{}; }
            if (!r.ok()) { error = failure(r, QUrl(server()), "share_inspect"); return std::nullopt; }
            // Only a readable OCS answer says anything about the share: a proxy's page doesn't.
            const auto data = r.data();
            if (r.ocs().isEmpty() || !(data.isArray() || data.isObject())) {
                error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::couldnt_read_nextclouds_reply_about(), {{"requestStage", "share_inspect"}, {"httpStatus", r.status}}};
                return std::nullopt;
            }
            const auto list = data.isArray() ? data.toArray() : QJsonArray{data};
            QList<QJsonObject> named;
            for (const auto& value : list) {
                // An entry without an ID can't show the recorded share is gone.
                const auto id = value.toObject().value("id").toVariant().toString();
                if (!value.isObject() || id.isEmpty()) {
                    error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::couldnt_read_nextclouds_reply_about(), {{"requestStage", "share_inspect"}, {"httpStatus", r.status}}};
                    return std::nullopt;
                }
                if (id == recordedId) named.append(value.toObject());
            }
            if (named.isEmpty()) { shareIdGone_ = true; return QJsonObject{}; }
            // Exactly one share with exactly that ID; anything else can't be told apart.
            if (named.size() != 1 || named.first()["share_type"].toInt(-1) != 3) {
                error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::nextcloud_didnt_the_expected_share(), {{"requestStage", "share_inspect"}}};
                return std::nullopt;
            }
            // It must also be a link to this file and, when a link was recorded, that link; otherwise
            // it can't be told apart, and is never used or deleted.
            const auto share = named.first();
            const auto fileId = receipt.objectReference["fileId"].toString();
            const auto listed = share["token"].toString();
            const auto token = shareToken(receipt.directUrl);
            const auto digest = progress["tokenDigest"].toString();
            const bool sameFile = !fileId.isEmpty() && share["item_source"].toVariant().toString() == fileId;
            const bool sameLink = !token.isEmpty() ? listed == token
                                : !digest.isEmpty() ? (!listed.isEmpty() && QString::fromLatin1(QCryptographicHash::hash(listed.toUtf8(), QCryptographicHash::Sha256).toHex()) == digest)
                                                    : true;
            if (!sameFile || !sameLink) {
                error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::the_recorded_share_no_longer(), {{"requestStage", "share_inspect"}}};
                return std::nullopt;
            }
            return share;
        }
        const auto r = client_.ocs("GET", server(), "/ocs/v2.php/apps/files_sharing/api/v1/shares?path=" + QString::fromLatin1(QUrl::toPercentEncoding(path)) + "&reshares=false");
        if (r.status == 404) return QJsonObject{};
        if (!r.ok()) { error = failure(r, QUrl(server()), "share_inspect"); return std::nullopt; }
        if (r.ocs().isEmpty() || !r.data().isArray()) {
            error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::couldnt_read_nextclouds_list_of(), {{"requestStage", "share_inspect"}, {"httpStatus", r.status}}};
            return std::nullopt;
        }
        // The recorded link: the receipt's token, or the digest of it History passed with a revoke.
        // The label is the fallback only when neither was recorded.
        const auto token = shareToken(receipt.directUrl);
        const auto digest = progress["tokenDigest"].toString();
        const auto digestOf = [](const QString& value) { return QString::fromLatin1(QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex()); };
        QList<QJsonObject> found;
        bool unmatchable = false;
        for (const auto& value : r.data().toArray()) {
            const auto share = value.toObject();
            // An entry that isn't a readable share can't show that put.gd's link is absent.
            if (!value.isObject() || share.value("id").toVariant().toString().isEmpty() || !share.value("share_type").isDouble()) {
                error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::couldnt_read_nextclouds_list_of(), {{"requestStage", "share_inspect"}, {"httpStatus", r.status}}};
                return std::nullopt;
            }
            if (share["share_type"].toInt(-1) != 3) continue;
            const auto listed = share["token"].toString();
            // Nextcloud hides the token of a link the caller can't manage (another user's link on
            // a shared file). Such a link can't be matched, so it can't prove put.gd's is absent.
            if (listed.isEmpty() && (!token.isEmpty() || !digest.isEmpty())) { unmatchable = true; continue; }
            const bool match = !token.isEmpty() ? listed == token : !digest.isEmpty() ? (!listed.isEmpty() && digestOf(listed) == digest) : share["label"].toString() == shareLabel(receipt);
            if (match) found.append(share);
        }
        if (found.size() > 1) {
            error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::nextcloud_has_more_than_one(), {{"requestStage", "share_inspect"}}};
            return std::nullopt;
        }
        if (found.isEmpty() && unmatchable) {
            error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::nextcloud_lists_a_link_to(), {{"requestStage", "share_inspect"}}};
            return std::nullopt;
        }
        return found.isEmpty() ? QJsonObject{} : found.first();
    }
    QJsonObject shareResult(const QString& status, StorageReceipt receipt, const QJsonObject& share = {}) {
        receipt.directUrl = status == "shared" ? sharePage(server(), share["token"].toString()) : QString();
        QJsonObject out{{"status", status}, {"receipt", receipt.toJson()}};
        // Names the ID this request found gone, so only that one is forgotten.
        if (shareIdGone_) out["forgetShareId"] = request_["progress"].toObject()["shareId"];
        if (status == "shared") {
            const auto expires = isoDate(share["expiration"].toString());
            if (!expires.isEmpty()) out["expiresAt"] = expires;
        }
        return out;
    }
    Reply deleteShare(const QJsonObject& share) {
        return client_.ocs("DELETE", server(), "/ocs/v2.php/apps/files_sharing/api/v1/shares/" + QString::number(share["id"].toVariant().toLongLong()));
    }
    QJsonObject share(Error& error, bool& uncertain) {
        const auto receipt = StorageReceipt::fromJson(request_["receipt"].toObject());
        const auto options = request_["options"].toObject();
        const auto action = options["action"].toString();
        if (!nextcloud()) { error = {"sharing_unsupported", putgd::strings::storage::dav_worker_main::plain_webdav_links_come_from(), {}}; return {}; }
        // A create that can't go ahead leaves the file uploaded and without a link, which History
        // offers to finish (Finish share link).
        const auto notMade = [&](Error e) { error = std::move(e); return action == "create" ? shareResult("private", receipt) : QJsonObject{{"status", "failed"}}; };
        if (auto e = resolveAccount()) return notMade(e);
        // The file must still be the one uploaded: a replaced file gets no link.
        Error checked;
        const auto current = identity(receipt, checked);
        if (current == "missing" || current == "foreign") return shareResult("changed", receipt);
        if (checked.details.value("reason") == "identity_unconfirmed") return notMade(checked);
        if (current != "own") { error = checked; return {{"status", "unknown"}}; }
        const auto path = receipt.objectReference["path"].toString(sharePath(receipt.objectReference["name"].toString()));
        Error lookup;
        const auto existing = ownShare(path, receipt, lookup);
        // Not told apart, or not read: a create that never started stays finishable.
        if (!existing) { if (action == "create") return notMade(lookup); error = lookup; return {{"status", action == "inspect" ? "unknown" : "failed"}}; }
        if (action == "inspect") return existing->isEmpty() || !publicReadOnly(*existing, receipt) ? shareResult("private", receipt) : shareResult("shared", receipt, *existing);
        if (action == "revoke") {
            if (existing->isEmpty()) return shareResult("revoked", receipt);
            const auto r = deleteShare(*existing);
            if (!r.ok() && r.status != 404) { error = failure(r, QUrl(server()), "share_revoke"); uncertain = r.status == 0; return {{"status", uncertain ? "unknown" : "failed"}}; }
            return shareResult("revoked", receipt);
        }
        if (action != "create") { error = {"invalid_request", putgd::strings::storage::dav_worker_main::unknown_sharing_action(), {}}; return {}; }
        // put.gd's own link from an earlier attempt is the link.
        if (!existing->isEmpty() && publicReadOnly(*existing, receipt)) return shareResult("shared", receipt, *existing);
        // Without the file's ID put.gd couldn't tell its link apart later, nor remove it: none is made.
        if (receipt.objectReference["fileId"].toString().isEmpty())
            return notMade({"webdav_protocol", putgd::strings::storage::dav_worker_main::nextcloud_didnt_report_files_id(), {{"requestStage", "share_create"}}});
        loadCapabilities();
        if (linkState() == 0) return notMade(sharingDisabled());
        if (passwordEnforced()) return notMade(passwordRequired());
        // Every value percent-encoded, "+" included: a form body reads "+" as a space.
        const auto field = [](const QString& name, const QString& value) { return name + "=" + QString::fromLatin1(QUrl::toPercentEncoding(value)); };
        QStringList form{field("path", path), field("shareType", "3"), field("permissions", "1"), field("label", shareLabel(receipt))};
        int days = options["expirationDays"].toInt(0);
        if (const auto enforced = enforcedDays(); enforced > 0) days = days > 0 ? qMin(days, enforced) : enforced;
        if (days > 0) form.append(field("expireDate", QDate::currentDate().addDays(days).toString("yyyy-MM-dd")));
        if (auto e = checkpoint({{"schemaVersion", 1}, {"phase", "intent"}, {"action", "create"}, {"label", shareLabel(receipt)}})) return notMade(e);
        const auto r = client_.ocs("POST", server(), "/ocs/v2.php/apps/files_sharing/api/v1/shares", form.join('&').toUtf8());
        if (r.ok()) {
            const auto made = r.data().toObject();
            const auto shareId = made["id"].toVariant().toString();
            if (shareId.isEmpty() || made["token"].toString().isEmpty()) { error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::nextcloud_created_a_share_without(), {}}; uncertain = true; return {{"status", "unknown"}}; }
            // The share's ID is on record before the link is used.
            if (auto e = checkpoint({{"schemaVersion", 1}, {"phase", "created"}, {"shareId", shareId}})) { error = e; uncertain = true; return {{"status", "unknown"}}; }
            if (!publicReadOnly(made, receipt)) {
                // Not the public read-only link of this file: put.gd's own share goes again. Only a
                // confirmed removal leaves the file without a link; otherwise the outcome is unknown
                // and the journaled share ID stays.
                const auto removed = deleteShare(made);
                if (removed.ok() || removed.status == 404)
                    return notMade({"webdav_protocol", putgd::strings::storage::dav_worker_main::nextcloud_made_a_link_put(), {{"requestStage", "share_create"}}});
                // The share ID stays in the journal only, never in the error.
                error = failure(removed, QUrl(server()), "share_rollback");
                uncertain = true;
                return {{"status", "unknown"}};
            }
            return shareResult("shared", receipt, made);
        }
        // Nextcloud's own text only tells the cases apart; the message is put.gd's.
        // A request that may have reached the server is unknown, whatever its text says.
        if (uncertainAfter(r)) { error = failure(r, QUrl(server()), "share_create"); uncertain = true; return {{"status", "unknown"}}; }
        const auto message = r.ocsMessage();
        const auto classified = [&](Error e) {
            const auto statuses = failure(r, QUrl(server()), "share_create").details;
            for (auto it = statuses.begin(); it != statuses.end(); ++it) e.details.insert(it.key(), it.value());
            return notMade(e);
        };
        if (message.contains("assword", Qt::CaseInsensitive)) return classified(passwordRequired());
        if ((r.status == 403 || r.status == 404) && (message.contains("disabled", Qt::CaseInsensitive) || message.contains("not allowed", Qt::CaseInsensitive)))
            return classified(sharingDisabled());
        if (uncertainAfter(r)) { error = failure(r, QUrl(server()), "share_create"); uncertain = true; return {{"status", "unknown"}}; }
        return notMade(failure(r, QUrl(server()), "share_create"));
    }

    // Login Flow v2: the user signs in in the browser; put.gd polls until Nextcloud hands over an
    // app password, the flow times out, or the user cancels.
    QJsonObject signIn(Error& error) {
        const auto server = nextcloudServer(settings()["server"].toString());
        const bool insecure = settings()["allowInsecureHttp"].toBool();
        if (server.isEmpty()) { error = {"webdav_settings_invalid", putgd::strings::storage::dav_worker_main::enter_the_nextcloud_server_address(), {{"field", "server"}}}; return {}; }
        if (!http::transportAllowed(QUrl(server), insecure)) {
            error = {"webdav_plain_http_refused", putgd::strings::storage::dav_worker_main::signing_in_over_plain_http(), {}};
            return {};
        }
        destination_.settings["server"] = server;
        Client client({}, {}, insecure);
        const auto entered = QUrl(server);
        const auto start = client.send("POST", QUrl(server + "/index.php/login/v2"), {{"Accept", "application/json"}, {"User-Agent", "put.gd (" + QHostInfo::localHostName().left(64).toUtf8() + ")"}});
        if (start.status == 404 || start.status == 405) {
            error = {"nextcloud_signin_unavailable", putgd::strings::storage::dav_worker_main::server_doesnt_support_nextcloud_browser(), {}};
            return {};
        }
        if (!start.ok()) { error = failure(start, entered, "sign_in"); return {}; }
        const auto flow = QJsonDocument::fromJson(start.body).object();
        const QUrl login(flow["login"].toString(), QUrl::StrictMode);
        const QUrl endpoint(flow["poll"].toObject()["endpoint"].toString(), QUrl::StrictMode);
        const auto token = flow["poll"].toObject()["token"].toString();
        if (token.isEmpty() || !login.isValid() || !endpoint.isValid()) {
            error = {"nextcloud_not_found", putgd::strings::storage::dav_worker_main::not_nextcloud(server), {}};
            return {};
        }
        // The browser page and the poll stay on the server the user entered, below its base.
        if (!loginPageAllowed(login, server, insecure) || !loginPageAllowed(endpoint, server, insecure)) {
            error = {"nextcloud_server_mismatch", putgd::strings::storage::dav_worker_main::nextcloud_returned_a_different_address(), {}};
            return {};
        }
        stdio.emitLine({{"event", "signIn"}, {"url", login.toString(QUrl::FullyEncoded)}});
        QElapsedTimer clock;
        clock.start();
        const auto timeout = qBound(1000, request_["timeoutMs"].toInt(signInTimeoutMs), signInTimeoutMs);
        QJsonObject granted;
        while (true) {
            if (cancelled.load()) { error = {"nextcloud_signin_cancelled", putgd::strings::storage::common::sign_in_cancelled(), {}}; return {}; }
            const auto remaining = timeout - int(clock.elapsed());
            if (remaining <= 0) { error = {"nextcloud_signin_timeout", putgd::strings::storage::dav_worker_main::sign_in_wasnt_finished_in(), {}}; return {}; }
            OneShot body("token=" + QUrl::toPercentEncoding(token));
            const auto poll = client.send("POST", endpoint, {{"Content-Type", "application/x-www-form-urlencoded"}, {"Accept", "application/json"}}, &body, false, {},
                                          qMin(requestTimeoutMs, remaining));
            if (poll.ok()) { granted = QJsonDocument::fromJson(poll.body).object(); break; }
            // Only "not yet" (404) waits; a TLS or connection failure ends sign-in with its own error.
            if (poll.status != 404) { error = failure(poll, endpoint, "sign_in_poll"); return {}; }
            // The pause between polls ends at the deadline at the latest.
            for (int wait = 0; wait < 40 && !cancelled.load(); ++wait) {
                const auto left = timeout - clock.elapsed();
                if (left <= 0) break;
                QThread::msleep(qMin<qint64>(50, left));
            }
        }
        const QUrl returned(granted["server"].toString());
        const auto loginName = granted["loginName"].toString();
        auto appPassword = granted["appPassword"].toString();
        if (loginName.isEmpty() || appPassword.isEmpty()) { error = {"webdav_protocol", putgd::strings::storage::dav_worker_main::nextcloud_finished_sign_in_without(), {}}; return {}; }
        Client signedIn(loginName, appPassword, insecure);
        // A grant put.gd won't keep goes back to the resident with the error, which revokes it in a
        // helper of its own: this one may be stopping (a cancelled sign-in sends nothing more).
        const auto drop = [&](Error e) {
            error = std::move(e);
            error.details["grantReturned"] = true;
            QJsonObject grant{{"loginName", loginName}, {"appPassword", appPassword}, {"binding", binding(settings(), provider_)}};
            appPassword.fill(QChar('\0'));
            return grant;
        };
        if (!sameOrigin(returned, entered) || !loginPageAllowed(QUrl(returned.toString() + "/"), server, insecure))
            return drop({"nextcloud_server_mismatch", putgd::strings::storage::dav_worker_main::nextcloud_finished_sign_in_a(), {}});
        if (cancelled.load()) return drop({"nextcloud_signin_cancelled", putgd::strings::storage::common::sign_in_cancelled(), {}});
        const auto user = signedIn.ocs("GET", server, "/ocs/v2.php/cloud/user");
        if (!user.ok()) return drop(failure(user, entered, "account"));
        account_ = user.data().toObject();
        userId_ = account_["id"].toString();
        if (userId_.isEmpty()) return drop(notNextcloud(user));
        const auto caps = signedIn.ocs("GET", server, "/ocs/v2.php/cloud/capabilities");
        if (caps.ok()) capabilities_ = caps.data().toObject();
        auto out = accountJson();
        out["loginName"] = loginName;
        out["appPassword"] = appPassword;
        out["binding"] = binding(settings(), provider_, userId_);
        appPassword.fill(QChar('\0'));
        return out;
    }
    // Revokes the app password on the server. A password that is already gone, or one that is the
    // account's own password (not an app password), is not revoked and not an error.
    QJsonObject signOut(Error& error) {
        if (client_.anonymous()) return {{"revoked", false}};
        const auto r = client_.ocs("DELETE", server(), "/ocs/v2.php/core/apppassword");
        if (r.ok()) return {{"revoked", true}};
        if (r.status == 401 || r.status == 403 || r.status == 404) return {{"revoked", false}};
        error = failure(r, QUrl(server()), "sign_out");
        return {{"revoked", false}};
    }

    // Synthetic test file through the production upload path, fetched anonymously through the
    // link put.gd would hand out and compared byte for byte, then removed with If-Match. Every
    // step that could change the server is journaled first.
    QJsonObject testDestination(Error& error) {
        QJsonObject out;
        QJsonArray warnings;
        const auto warn = [&](const QString& code, const QString& message) { warnings.append(QJsonObject{{"code", code}, {"message", message}}); out["warnings"] = warnings; };
        if (nextcloud()) {
            if ((error = resolveAccount())) return out;
            loadCapabilities();
            out = accountJson();
            if (linkState() == 0) { error = sharingDisabled(); return out; }
            if (passwordEnforced()) { error = passwordRequired(); return out; }
            if (const auto days = enforcedDays(); days > 0)
                warn("nextcloud_share_expiry_enforced", putgd::strings::storage::dav_worker_main::share_expiry_days(days));
            bool created = false;
            // The folder Test may create is journaled before it is.
            if ((error = checkpoint({{"schemaVersion", 1}, {"phase", "synthetic_folder_intent"}, {"folder", settings()["folder"]},
                                     {"target", canonicalUrl(folder())}, {"userId", userId_}}))) return out;
            if ((error = ensureFolder(&created))) return out;
            out["folderCreated"] = created;
        } else {
            // A Nextcloud server works better as a Nextcloud destination; never switched by itself.
            const auto base = nextcloudServer(settings()["address"].toString());
            const auto status = anonymous_.send("GET", QUrl(base + "/status.php"), {{"Accept", "application/json"}});
            const auto product = QJsonDocument::fromJson(status.body).object();
            if (status.ok() && product["installed"].toBool() && product.contains("versionstring")) {
                out["nextcloudDetected"] = true;
                warn("webdav_is_nextcloud", putgd::strings::storage::dav_worker_main::is_a_nextcloud_server_change());
            }
            const auto probe = propfind(folder());
            if (probe.status == 404 || probe.status == 409) { error = folderMissing(); return out; }
            if (probe.status != 207) { error = failure(probe, folder(), probe.status == 0 ? "connect" : "folder"); return out; }
            if (!parsePropfind(probe.body).collection) { error = {"webdav_folder_missing", putgd::strings::storage::dav_worker_main::folder_address_points_to_a(), {{"field", "address"}}}; return out; }
        }
        const auto synthetic = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto bytes = QByteArray("put.gd connection test " + synthetic.toUtf8() + "\n");
        QTemporaryDir dir;
        const auto path = dir.filePath("synthetic.txt");
        QFile temporary(path);
        if (!dir.isValid() || !temporary.open(QIODevice::WriteOnly) || temporary.write(bytes) != bytes.size()) { error = {"synthetic_artifact_failed", putgd::strings::storage::common::couldnt_create_a_temporary_test(), {}}; return out; }
        temporary.close();
        Artifact artifact;
        artifact.id = "synthetic-" + synthetic;
        artifact.path = path;
        artifact.name = "putgd-test-" + synthetic + ".txt";
        artifact.mime = "text/plain";
        artifact.bytes = bytes.size();
        artifact.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        request_["candidate"] = artifact.name;
        request_["artifact"] = artifact.toJson();
        request_["publicationId"] = synthetic;
        request_["condition"] = "absent";
        if (auto e = checkpoint({{"schemaVersion", 1}, {"phase", "synthetic_upload_intent"}, {"destination", destination_.toJson()},
                                 {"objectReference", reference(artifact.name)}, {"publicationId", synthetic}, {"sha256", artifact.sha256}, {"bytes", double(artifact.bytes)}})) {
            error = e;
            return out;
        }
        bool uncertain = false;
        const auto uploaded = upload(error, uncertain);
        out["uploadStatus"] = uploaded["status"].toString(uncertain || !error ? "unknown" : "failed");
        if (error || uploaded["status"] != "uploaded") {
            if (!error) error = {"synthetic_collision", putgd::strings::storage::common::couldnt_reserve_a_temporary_test(), {}};
            return out;
        }
        const auto receipt = StorageReceipt::fromJson(uploaded["receipt"].toObject());
        // The journal keeps the receipt without its link: a Nextcloud link's token is a secret in its path.
        auto recorded = receipt;
        recorded.directUrl.clear();
        if (auto e = checkpoint({{"schemaVersion", 1}, {"phase", "synthetic_uploaded"}, {"receipt", recorded.toJson()}})) error = e;
        out["receipt"] = recorded.toJson();
        const bool validator = strongTag(receipt.concurrencyToken);
        const auto probeStep = [&](const QString& step) { return checkpoint({{"schemaVersion", 1}, {"phase", "synthetic_probe"}, {"step", step}, {"target", recorded.toJson()}}); };
        QString link, fetchUrl;
        if (!error && nextcloud()) {
            request_["receipt"] = receipt.toJson();
            request_["options"] = QJsonObject{{"action", "create"}};
            bool shareUncertain = false;
            const auto shared = share(error, shareUncertain);
            out["shareStatus"] = shared["status"];
            if (shared["status"] == "shared") {
                link = StorageReceipt::fromJson(shared["receipt"].toObject()).directUrl;
                fetchUrl = shareDownload(server(), shareToken(link));
                if (shared.contains("expiresAt")) out["expiresAt"] = shared["expiresAt"];
            }
        } else if (!error) {
            link = receipt.directUrl;
            fetchUrl = link;
            // Whether the server honours the preconditions put.gd relies on: a second create must be
            // refused. The probe sends the same bytes, so a server that ignores it changes nothing.
            if (!validator) warn("webdav_no_etag", putgd::strings::storage::dav_worker_main::the_server_didnt_a_strong());
            else if (auto e = probeStep("conditional_create")) error = e;
            else {
                OneShot again(bytes);
                const auto second = client_.send("PUT", file(artifact.name), {{"If-None-Match", "*"}, {"Content-Type", "text/plain"}}, &again);
                out["conditionalCreate"] = second.status == 412;
                if (second.status != 412)
                    warn("webdav_conditional_create_ignored", putgd::strings::storage::dav_worker_main::the_server_doesnt_refuse_a());
            }
        }
        if (!error && nextcloud() && link.isEmpty())
            error = {"public_url_unreachable", shareMissing(out["shareStatus"]), {}};
        if (!link.isEmpty()) out["link"] = redactShareTokens(link);
        bool reachable = false;
        if (!fetchUrl.isEmpty()) {
            const auto fetched = anonymous_.fetch(QUrl(fetchUrl, QUrl::StrictMode), origin());
            reachable = fetched.status == 200 && fetched.body == bytes;
            out["linkStatus"] = fetched.status;
            if (!reachable && !error) {
                const bool page = fetched.status == 200 && fetched.header("content-type").startsWith("text/html");
                if (page) error = {"public_url_unreachable", nextcloud() ? putgd::strings::storage::dav_worker_main::the_upload_worked_but_the()
                                                                         : putgd::strings::storage::dav_worker_main::the_upload_worked_but_the_2(), {{"httpStatus", fetched.status}}};
                else if (fetched.status == 0) error = {"public_url_unreachable", putgd::strings::storage::dav_worker_main::test_link_failed(fetched.detail), {{"httpStatus", 0}}};
                else error = {"public_url_unreachable", nextcloud() ? putgd::strings::storage::dav_worker_main::test_link_status_nextcloud(fetched.status)
                                                                     : putgd::strings::storage::dav_worker_main::test_link_status_webdav(fetched.status),
                              {{"httpStatus", fetched.status}}};
            }
        }
        out["publicReachable"] = reachable;
        if (!validator) {
            // Without a usable ETag put.gd can't be sure the file there is the test's: it stays.
            out["cleanupStatus"] = "retained";
            warn("webdav_test_file_left", putgd::strings::storage::dav_worker_main::test_file_kept(artifact.name));
            return out;
        }
        if (!nextcloud()) {
            const auto wrong = probeStep("conditional_delete");
            if (wrong) { if (!error) error = wrong; out["cleanupStatus"] = "retained"; return out; }
            const auto refused = client_.send("DELETE", file(artifact.name), {{"If-Match", "\"putgd-test-mismatch\""}});
            out["conditionalDelete"] = refused.status == 412;
            if (refused.status != 412 && !refused.ok()) {
                // Neither refused for the ETag nor done: the probe says nothing about If-Match.
                warn("webdav_conditional_delete_unchecked", putgd::strings::storage::dav_worker_main::couldnt_check_whether_the_server(refused.status));
            } else if (refused.status != 412) {
                // The warning only once the file is confirmed gone: then the delete took effect.
                const auto after = propfind(file(artifact.name));
                if (after.status != 404)
                    warn("webdav_conditional_delete_unchecked", putgd::strings::storage::dav_worker_main::couldnt_check_whether_the_server(refused.status));
                else {
                    warn("webdav_conditional_delete_ignored", putgd::strings::storage::dav_worker_main::the_server_ignored_match_deleted());
                    // Removed only once that is on record.
                    if (auto e = checkpoint({{"schemaVersion", 1}, {"phase", "done"}, {"target", recorded.toJson()}})) { if (!error) error = e; out["cleanupStatus"] = "unknown"; return out; }
                    out["cleanupStatus"] = "removed";
                    return out;
                }
            }
        }
        request_["receipt"] = recorded.toJson();
        request_["progress"] = QJsonObject{};
        Error cleanup;
        bool cleanupUncertain = false;
        const auto removed = remove(cleanup, cleanupUncertain);
        out["cleanupStatus"] = removed["status"];
        out["cleanupProgress"] = removed["progress"];
        // Not removed (changed meanwhile, or unknown): the file stays, and the user is told which.
        if (!QStringList{"removed", "missing"}.contains(removed["status"].toString()))
            warn("webdav_test_file_left", testFileLeft(artifact.name, removed["status"]));
        if (!error && cleanup) error = cleanup;
        return out;
    }
};
}
}

int main(int argc, char** argv) {
    return putgd::dav::stdio.runSession(argc, argv, "putgd-webdav-worker", putgd::buildManifestJson(), putgd::useHostCaBundle,
        [](const putgd::worker::Stdio::Serve& serve) {
            QNetworkAccessManager nam;
            nam.setCookieJar(new putgd::dav::NoCookies);
            serve([&](QJsonObject& request, putgd::Error& error, bool& uncertain) {
                putgd::dav::Worker worker(nam, request);
                request = {};
                return worker.run(error, uncertain);
            });
        });
}
