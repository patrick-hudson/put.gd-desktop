#include "core/Recovery.h"
// putgd-uguu-worker: one Uguu request per process.
//
// The resident writes one request line on stdin: {schemaVersion:1, method, destination, ...}.
// Uguu takes no credentials, so none is ever sent here. Later stdin lines are {"cancel":true};
// a closed stdin cancels. The worker writes newline JSON on stdout: {"event":"progress",...}
// and one final {"ok":true,"result":{...}} or {"ok":false,"error":{...},"uncertain":bool}.
// All HTTP happens here (Qt Network); the resident links none of it.
#include "UguuCommon.h"
#include "core/BuildInfo.h"
#include "core/CaBundle.h"
#include "core/StorageProvider.h"
#include "storage/worker/WorkerStdio.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <cstring>
#include "putgd/strings/storage.h"
namespace putgd::uguu {
namespace {
constexpr qint64 maximumLine = 64 * 1024;
constexpr qsizetype maximumReplyBytes = 64 * 1024;
worker::Stdio stdio{maximumLine, "uguu"};
auto& cancelled = stdio.cancelled;
Error stoppedError() { return {"cancelled", putgd::strings::storage::common::upload_cancelled(), {}}; }

// The request body: bytes before the file, the file, bytes after it. It can be read exactly
// once: Qt Network silently sends a request again when the server closes the connection
// before replying, and a body it cannot rewind turns that into an error, so no upload is
// ever repeated behind put.gd's back.
class Body final : public QIODevice {
public:
    Body(QByteArray before, const QString& path, qint64 fileBytes, QByteArray after)
        : before_(std::move(before)), after_(std::move(after)), file_(path), fileBytes_(fileBytes) {}
    bool open(OpenMode mode) override {
        if (fileBytes_ > 0 && !file_.open(QIODevice::ReadOnly)) return false;
        return QIODevice::open(mode);
    }
    void close() override { file_.close(); QIODevice::close(); }
    bool isSequential() const override { return true; }
    qint64 total() const { return before_.size() + fileBytes_ + after_.size(); }
    qint64 bytesAvailable() const override { return (total() - read_) + QIODevice::bytesAvailable(); }
    bool atEnd() const override { return read_ >= total() && QIODevice::bytesAvailable() == 0; }
    bool reset() override { return false; }
    qint64 size() const override { return qMax<qint64>(total(), 1); }
    bool consumed() const { return read_ >= total(); }
    qint64 before() const { return before_.size(); }
protected:
    qint64 readData(char* data, qint64 maximum) override {
        qint64 done = 0;
        while (done < maximum && read_ < total()) {
            qint64 n = 0;
            if (read_ < before_.size()) {
                n = qMin(maximum - done, before_.size() - read_);
                std::memcpy(data + done, before_.constData() + read_, size_t(n));
            } else if (read_ < before_.size() + fileBytes_) {
                n = file_.read(data + done, qMin(maximum - done, before_.size() + fileBytes_ - read_));
                if (n <= 0) return done > 0 ? done : -1;
            } else {
                const auto offset = read_ - before_.size() - fileBytes_;
                n = qMin(maximum - done, after_.size() - offset);
                std::memcpy(data + done, after_.constData() + offset, size_t(n));
            }
            read_ += n;
            done += n;
        }
        if (done == 0) return read_ >= total() ? -1 : 0;
        return done;
    }
    qint64 writeData(const char*, qint64) override { return -1; }
private:
    QByteArray before_, after_;
    QFile file_;
    qint64 fileBytes_ = 0, read_ = 0;
};

struct Exchange {
    int status = 0;          // HTTP status; 0 when no reply arrived
    QByteArray body;         // at most maximumReplyBytes
    QUrl location;           // a redirect's target, never followed
    bool reached = false;    // the complete request was handed to the transport
    bool connected = false;  // the connection was up before the request ended
    bool stopped = false;    // cancelled
    bool deadline = false;   // past the connect or request deadline
    bool cut = false;        // a status arrived, but the reply ended early
    QString detail;          // bounded transport description, never request data
};
QString transportReason(QNetworkReply::NetworkError error) {
    switch (error) {
    case QNetworkReply::ConnectionRefusedError: return putgd::strings::storage::transport::connection_refused();
    case QNetworkReply::RemoteHostClosedError: return putgd::strings::storage::transport::the_server_closed_the_connection();
    case QNetworkReply::HostNotFoundError: return putgd::strings::storage::transport::host_not_found();
    case QNetworkReply::TimeoutError: return putgd::strings::storage::transport::timed_out();
    case QNetworkReply::SslHandshakeFailedError: return putgd::strings::storage::transport::the_tls_handshake_failed_the();
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError: return putgd::strings::storage::transport::the_network_is_unavailable();
    case QNetworkReply::ContentReSendError: return putgd::strings::storage::transport::the_connection_closed_before_the();
    case QNetworkReply::OperationCanceledError: return putgd::strings::storage::transport::stopped();
    default: return putgd::strings::storage::transport::network_error_error(int(error));
    }
}
// A cookie jar that keeps nothing: every request goes out as from a fresh visitor.
class NoCookies final : public QNetworkCookieJar {
public:
    bool setCookiesFromUrl(const QList<QNetworkCookie>&, const QUrl&) override { return false; }
};

class Client {
public:
    Client(int connectMs, int requestMs) : connectMs_(connectMs), requestMs_(requestMs) { nam_.setCookieJar(new NoCookies); }
    // One request; redirects are never followed: put.gd sends a file only to the address the
    // user entered. `sent` reports body bytes the transport has read.
    Exchange send(const QByteArray& verb, const QUrl& url, const QByteArray& contentType, Body* body, const std::function<void(qint64)>& sent = {}) {
        Exchange out;
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        // HTTP/1.1: one request on one connection, so "was it sent" has a plain answer.
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        request.setRawHeader("User-Agent", QByteArray("put.gd/") + buildVersion());
        request.setRawHeader("Accept", "application/json");
        request.setRawHeader("Accept-Encoding", "identity");
        if (!contentType.isEmpty()) request.setRawHeader("Content-Type", contentType);
        QNetworkReply* reply = nullptr;
        if (body) {
            request.setHeader(QNetworkRequest::ContentLengthHeader, body->total());
            request.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
            reply = nam_.sendCustomRequest(request, verb, body);
        } else reply = nam_.sendCustomRequest(request, verb);
        QEventLoop loop;
        bool requestSent = false;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(reply, &QNetworkReply::requestSent, &loop, [&] { requestSent = true; out.connected = true; });
        QObject::connect(reply, &QNetworkReply::encrypted, &loop, [&] { out.connected = true; });
        QObject::connect(reply, &QNetworkReply::metaDataChanged, &loop, [&] { out.connected = true; });
        QObject::connect(reply, &QNetworkReply::uploadProgress, &loop, [&](qint64 bytes, qint64) {
            if (bytes > 0) out.connected = true;
            if (sent) sent(bytes);
        });
        const auto take = [&](const QByteArray& chunk) {
            if (out.body.size() < maximumReplyBytes) out.body.append(chunk.left(maximumReplyBytes - out.body.size()));
        };
        QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] { take(reply->readAll()); });
        QTimer poll;
        poll.setInterval(50);
        QElapsedTimer clock;
        clock.start();
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (out.stopped || out.deadline) return;
            if (cancelled.load()) { out.stopped = true; reply->abort(); }
            else if (clock.elapsed() > requestMs_ || (!out.connected && clock.elapsed() > connectMs_)) { out.deadline = true; reply->abort(); }
        });
        poll.start();
        if (!reply->isFinished()) loop.exec();
        poll.stop();
        out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        out.location = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        take(reply->readAll());
        out.reached = body ? body->consumed() : requestSent;
        const auto failure = reply->error();
        if (out.status == 0 || out.stopped || out.deadline) {
            if (out.stopped || out.deadline) out.status = 0;
            out.detail = out.stopped ? QStringLiteral("cancelled")
                       : out.deadline ? (out.connected ? putgd::strings::storage::transport::no_reply_within_the_request() : putgd::strings::storage::transport::could_not_connect_within_the())
                                      : transportReason(failure);
        } else if (failure != QNetworkReply::NoError && !(out.status >= 300 && int(failure) > 200 && failure != QNetworkReply::ContentReSendError &&
                                                         failure != QNetworkReply::ProtocolUnknownError && failure != QNetworkReply::ProtocolFailure)) {
            // A status that is not itself an error, ended by a transport error: not a whole reply.
            out.cut = true;
            out.detail = failure == QNetworkReply::ContentReSendError ? putgd::strings::storage::transport::the_connection_closed_before_the_2() : transportReason(failure);
        }
        reply->deleteLater();
        return out;
    }
private:
    QNetworkAccessManager nam_;
    int connectMs_, requestMs_;
};

// A multipart/form-data body around Uguu's one file field, files[].
struct Form {
    QByteArray boundary = "putgd-" + QUuid::createUuid().toString(QUuid::Id128).toLatin1();
    QByteArray before, after;
    void file(const QByteArray& name, const QByteArray& fileName, const QByteArray& mime) {
        before += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"; filename=\"" + fileName + "\"\r\nContent-Type: " + mime + "\r\n\r\n";
        after = "\r\n--" + boundary + "--\r\n";
    }
    QByteArray contentType() const { return "multipart/form-data; boundary=" + boundary; }
};
// The file name sent with the upload: Uguu keeps only its extension, so anything that is not
// a plain letter, digit, dot, dash or underscore is replaced; the extension is kept as is.
QByteArray formFileName(const QString& name) {
    QByteArray out;
    for (const auto c : name) out.append(c.unicode() < 0x80 && (c.isLetterOrNumber() || c == '.' || c == '-' || c == '_') ? char(c.unicode()) : '_');
    // A long name is shortened before its extension, which decides what the server accepts.
    if (out.size() > 200) {
        const auto dot = out.lastIndexOf('.');
        const auto extension = dot > 0 && out.size() - dot <= 33 ? out.mid(dot) : QByteArray();
        out = out.left(200 - extension.size()) + extension;
    }
    return out.isEmpty() ? QByteArray("upload") : out;
}
QByteArray safeMime(const QString& mime) {
    for (const auto c : mime) if (c.unicode() <= 0x20 || c.unicode() >= 0x7f || c == '"' || c == ';') return "application/octet-stream";
    return mime.isEmpty() ? QByteArray("application/octet-stream") : mime.toLatin1();
}

class Worker {
public:
    explicit Worker(const QJsonObject& request) : request_(request), destination_(Destination::fromJson(request["destination"].toObject())),
          client_(destination_.settings.value("connectTimeoutMs").toInt(10000), destination_.settings.value("requestTimeoutMs").toInt(600000)) {}
    QJsonObject run(Error& error, bool& uncertain) {
        const auto method = request_.value("method").toString();
        if (destination_.providerId != providerId) { error = {"uguu_protocol", putgd::strings::storage::uguu_worker_main::request_is_not_an_uguu(), {}}; return {}; }
        if (auto e = validateSettings(destination_.settings)) { error = e; return {}; }
        if (destination_.settings.value("server").toString().isEmpty()) { error = {"uguu_settings_invalid", putgd::strings::storage::uguu_worker_main::enter_your_uguu_servers_address(), {{"field", "server"}}}; return {}; }
        if (method == "upload") return upload(error, uncertain);
        if (method == "testDestination") return testDestination(error);
        error = {"uguu_protocol", putgd::strings::storage::common::unsupported_worker_method(), {}};
        return {};
    }
private:
    QString server() const { return serverLabel(destination_.settings); }
    // A refusal the server answered with, quoting what it said where that is short, plain text.
    Error refusal(const Exchange& r, const QString& stage) const {
        const auto said = replyDescription(r.body);
        const QJsonObject details{{"requestStage", stage}, {"httpStatus", r.status}};
        // The server's words, quoted when there are any, end with one period whether or not it wrote one.
        const bool quoted = !said.isEmpty();
        const auto words = said.endsWith('.') ? said.chopped(1) : said;
        if (r.status == 413)
            return {"uguu_too_large", quoted ? putgd::strings::storage::uguu_worker_main::too_large_said(server(), words)
                                             : putgd::strings::storage::uguu_worker_main::too_large(server()), details};
        if (r.status == 415)
            return {"uguu_type_refused", quoted ? putgd::strings::storage::uguu_worker_main::type_refused_said(server(), words)
                                                : putgd::strings::storage::uguu_worker_main::type_refused(server()), details};
        if (r.status == 429 || said.startsWith(QLatin1String("Rate limit"), Qt::CaseInsensitive))
            return {"uguu_rate_limited", quoted ? putgd::strings::storage::uguu_worker_main::rate_limited_said(server(), r.status, words)
                                                : putgd::strings::storage::uguu_worker_main::rate_limited(server(), r.status), details};
        if (r.status >= 500)
            return {"uguu_server_error", quoted ? putgd::strings::storage::uguu_worker_main::server_error_said(server(), r.status, words)
                                                : putgd::strings::storage::uguu_worker_main::server_error(server(), r.status), details};
        return {"uguu_request_refused", quoted ? putgd::strings::storage::uguu_worker_main::refused_said(server(), r.status, words)
                                               : putgd::strings::storage::uguu_worker_main::refused(server(), r.status), details};
    }
    QJsonObject upload(Error& error, bool& uncertain) {
        const auto artifact = Artifact::fromJson(request_.value("artifact").toObject());
        const auto reference = request_.value("objectReference").toObject();
        const auto fileName = request_.value("candidate").toString();
        if (reference.value("nonce").toString().isEmpty() || fileName.isEmpty()) { error = {"uguu_protocol", putgd::strings::storage::common::the_upload_request_is_incomplete(), {}}; return {}; }
        stdio.progress("preparing", 0, artifact.bytes);
        // The saved copy is checked before it goes out: a changed file is never uploaded.
        {
            QFile file(artifact.path);
            QCryptographicHash hash(QCryptographicHash::Sha256);
            if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file)) {
                error = {"artifact_invalid", putgd::strings::storage::common::the_temporary_file_upload_is(), {}};
                return {{"status", "failed"}};
            }
            if (file.size() != artifact.bytes || QString::fromLatin1(hash.result().toHex()) != artifact.sha256) {
                error = {"artifact_changed", putgd::strings::storage::common::the_temporary_file_changed_before(), {}};
                return {{"status", "failed"}};
            }
        }
        if (cancelled.load()) { error = stoppedError(); return {{"status", "failed"}}; }
        Form form;
        form.file("files[]", formFileName(fileName), safeMime(artifact.mime));
        Body body(form.before, artifact.path, artifact.bytes, form.after);
        if (!body.open(QIODevice::ReadOnly)) { error = {"artifact_invalid", putgd::strings::storage::common::couldnt_read_the_temporary_upload(), {}}; return {{"status", "failed"}}; }
        const auto sent = [&](qint64 bytes) { stdio.progress("uploading", qBound<qint64>(0, bytes - body.before(), artifact.bytes), artifact.bytes); };
        const auto r = client_.send("POST", uploadUrl(destination_.settings), form.contentType(), &body, sent);
        const auto resend = [](const QString& message) {
            return putgd::strings::storage::common::two_sentences(message, putgd::strings::storage::uguu_worker_main::resend());
        };
        if (r.status == 0) {
            const QJsonObject details{{"requestStage", "upload"}, {"transport", r.detail}};
            if (!r.reached) {
                if (r.stopped) { error = stoppedError(); return {{"status", "failed"}}; }
                error = r.connected
                    ? recoveryError("uguu_upload_interrupted", strings::storage::uguu_worker_main::upload_interrupted(r.detail),
                                    strings::storage::recovery::retry_uguu(server()), details)
                    : Error{"uguu_connect_failed", putgd::strings::storage::uguu_worker_main::upload_unreachable(server(), r.detail), details};
                return {{"status", "failed"}};
            }
            uncertain = true;
            error = {"uguu_outcome_unknown", resend(putgd::strings::storage::uguu_worker_main::no_reply(r.detail)), details};
            return {{"status", "unknown"}};
        }
        if (r.status >= 300 && r.status < 400) {
            // put.gd never follows a redirect. One that came before the whole file was sent
            // stored nothing; one after it says nothing about what the server kept.
            error = {"uguu_redirected", putgd::strings::storage::uguu_worker_main::your_uguu_server_at_server_6(server(), r.status), {{"requestStage", "upload"}, {"httpStatus", r.status}}};
            if (r.reached) {
                uncertain = true;
                error.message = resend(error.message);
                return {{"status", "unknown"}};
            }
            return {{"status", "failed"}};
        }
        if (r.status < 200 || r.status >= 300) {
            error = refusal(r, "upload");
            // A gateway that gave up, or a server error once it had the whole request, doesn't
            // say what was stored: Uguu answers some failures after it stored the file ("Failed
            // to change file permissions", HTTP 500) in the same JSON as refusals before it. Only
            // its rate limit, checked before anything is stored, is a refusal among them.
            const bool rateLimited = error.code == QLatin1String("uguu_rate_limited") && isUguuRefusal(r.body);
            if (!rateLimited && (r.status == 408 || r.status == 502 || r.status == 504 || (r.status >= 500 && r.reached))) {
                uncertain = true;
                error.code = "uguu_outcome_unknown";
                error.message = resend(error.message);
                return {{"status", "unknown"}};
            }
            return {{"status", "failed"}};
        }
        if (r.cut) {
            uncertain = true;
            error = {"uguu_outcome_unknown", resend(putgd::strings::storage::uguu_worker_main::reply_cut(r.status, r.detail)),
                     {{"requestStage", "response"}, {"httpStatus", r.status}, {"transport", r.detail}}};
            return {{"status", "unknown"}};
        }
        if (isUguuRefusal(r.body)) {
            // A 200 that still says success:false: refused, nothing stored.
            error = refusal(r, "upload");
            error.code = "uguu_request_refused";
            return {{"status", "failed"}};
        }
        stdio.progress("finalizing", artifact.bytes, artifact.bytes);
        QString why;
        const auto link = acceptedLink(destination_.settings, r.body, artifact.bytes, &why);
        if (link.isEmpty()) {
            // The server answered with something other than a link put.gd trusts: the file may
            // be stored, but nothing from that reply is recorded, copied or shown as a link.
            uncertain = true;
            error = {"uguu_response_unusable", resend(putgd::strings::storage::uguu_worker_main::link_untrusted(server(), r.status, why)),
                     {{"requestStage", "response"}, {"httpStatus", r.status}, {"replyBytes", double(r.body.size())}}};
            return {{"status", "unknown"}};
        }
        StorageReceipt receipt;
        receipt.destination = destination_;
        receipt.directUrl = link;
        receipt.publicationId = request_.value("publicationId").toString();
        receipt.concurrencyToken = reference.value("nonce").toString();
        receipt.objectReference = {{"schemaVersion", 1}, {"nonce", reference["nonce"]}, {"url", link}, {"sha256", artifact.sha256}, {"bytes", double(artifact.bytes)}};
        return {{"status", "uploaded"}, {"receipt", receipt.toJson()}};
    }
    // Uploads nothing: a GET of upload.php, which an Uguu server answers with its own
    // JSON refusal ("No input file(s)", HTTP 400). That answer says the address is an Uguu
    // install; anything else says it isn't, or that something in front of it changed the reply.
    QJsonObject testDestination(Error& error) {
        const auto url = uploadUrl(destination_.settings);
        const auto r = client_.send("GET", url, {}, nullptr);
        QJsonObject result{{"service", serviceName()}, {"server", server()}, {"uploaded", false}};
        if (r.status == 0) {
            result["reachable"] = false;
            error = {"uguu_connect_failed", putgd::strings::storage::uguu_worker_main::test_unreachable(server(), r.detail), {{"transport", r.detail}}};
            return result;
        }
        result["reachable"] = true;
        result["httpStatus"] = r.status;
        const bool uguu = r.status == 400 && isNoFileRefusal(r.body);
        result["uguu"] = uguu;
        if (uguu) return result;
        if (r.status >= 300 && r.status < 400) {
            const bool https = r.location.scheme() == QLatin1String("https") && url.scheme() == QLatin1String("http");
            error = {"uguu_redirected", https ? putgd::strings::storage::uguu_worker_main::test_redirect_https(server(), r.status)
                                       : putgd::strings::storage::uguu_worker_main::test_redirect(server(), r.status), {{"httpStatus", r.status}}};
            return result;
        }
        if (r.status >= 500) { error = {"uguu_server_error", putgd::strings::storage::uguu_worker_main::your_uguu_server_at_server_8(server(), r.status), {{"httpStatus", r.status}}}; return result; }
        error = {"uguu_not_detected", putgd::strings::storage::uguu_worker_main::not_uguu(server(), r.status), {{"httpStatus", r.status}}};
        return result;
    }
    QJsonObject request_;
    Destination destination_;
    Client client_;
};
}
}

int main(int argc, char** argv) {
    return putgd::uguu::stdio.run(argc, argv, "putgd-uguu-worker", putgd::buildManifestJson(), putgd::useHostCaBundle,
        [](QJsonObject& request, putgd::Error& error, bool& uncertain) {
            putgd::uguu::Worker worker(request);
            request = {};
            return worker.run(error, uncertain);
        });
}
