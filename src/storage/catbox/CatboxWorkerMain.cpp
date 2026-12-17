#include "core/Recovery.h"
// putgd-catbox-worker: one Catbox or Litterbox request per process.
//
// The resident writes one request line on stdin: {schemaVersion:1, method, destination,
// secrets:{userhash}, ...}. The userhash arrives only there, never in argv or the environment,
// and is never echoed. Later stdin lines are {"ack":true} or {"ack":false,"error":{...}} for a
// checkpoint, and {"cancel":true}; a closed stdin cancels. The worker writes newline JSON on
// stdout: {"event":"progress",...}, {"event":"checkpoint","journal":{...}} (it then waits for
// the ack), and one final {"ok":true,"result":{...}} or {"ok":false,"error":{...},"uncertain":bool}.
// All HTTP happens here (Qt Network); the resident links none of it.
#include "CatboxCommon.h"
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
#include <QNetworkAccessManager>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <cstring>
#include <memory>
#include "putgd/strings/storage.h"
namespace putgd::catbox {
namespace {
constexpr qint64 maximumLine = 64 * 1024;
constexpr qsizetype maximumReplyBytes = 64 * 1024;
worker::Stdio stdio{maximumLine, "catbox"};
auto& cancelled = stdio.cancelled;
Error stoppedError() { return {"cancelled", putgd::strings::storage::common::upload_cancelled(), {}}; }

// The request body: bytes before the file, the file, bytes after it. It can be read exactly
// once: Qt Network silently sends a request again when the server closes the connection
// before replying, and a body it cannot rewind turns that into an error, so no upload is
// ever repeated behind put.gd's back.
class Body final : public QIODevice {
public:
    Body(QByteArray before, const QString& path, qint64 fileBytes, QByteArray after)
        : before_(std::move(before)), after_(std::move(after)), file_(path), fileBytes_(path.isEmpty() ? 0 : fileBytes) {}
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
    bool reached = false;    // the complete request was handed to the transport
    bool connected = false;  // the connection was up before the request ended
    bool stopped = false;    // cancelled
    bool deadline = false;   // past the connect or request deadline
    bool cut = false;        // a status arrived, but the reply ended early
    bool overflow = false;   // the reply was longer than put.gd keeps: what's kept isn't all of it
    QString detail;          // bounded transport description, never request data
    QString text() const { return QString::fromUtf8(body); }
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
    // One request; redirects are never followed: a moved API is not one put.gd sends a file
    // or a userhash to. `sent` reports body bytes the transport has read.
    Exchange send(const QByteArray& verb, const QUrl& url, const QByteArray& contentType, Body* body, const std::function<void(qint64)>& sent = {}) {
        Exchange out;
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        // HTTP/1.1: one request on one connection, so "was it sent" has a plain answer.
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        request.setRawHeader("User-Agent", QByteArray("put.gd/") + buildVersion());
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
            if (out.body.size() + chunk.size() > maximumReplyBytes) out.overflow = true;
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
        take(reply->readAll());
        out.reached = body ? body->consumed() : requestSent;
        const auto failure = reply->error();
        if (out.status == 0 || out.stopped || out.deadline) {
            if (out.stopped || out.deadline) out.status = 0;
            out.detail = out.stopped ? QStringLiteral("cancelled")
                       : out.deadline ? (out.connected ? putgd::strings::storage::transport::no_reply_within_the_request() : putgd::strings::storage::transport::could_not_connect_within_the())
                                      : transportReason(failure);
        } else if (failure != QNetworkReply::NoError && !(out.status >= 400 && int(failure) > 200 && failure != QNetworkReply::ContentReSendError &&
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

// A multipart/form-data body around one optional file part.
struct Form {
    QByteArray boundary = "putgd-" + QUuid::createUuid().toString(QUuid::Id128).toLatin1();
    QByteArray before, after;
    void field(const QByteArray& name, const QByteArray& value) {
        before += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n" + value + "\r\n";
    }
    void file(const QByteArray& name, const QByteArray& fileName, const QByteArray& mime) {
        before += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"; filename=\"" + fileName + "\"\r\nContent-Type: " + mime + "\r\n\r\n";
        after = "\r\n--" + boundary + "--\r\n";
    }
    void finish() { if (after.isEmpty()) after = "--" + boundary + "--\r\n"; }
    QByteArray contentType() const { return "multipart/form-data; boundary=" + boundary; }
};
// The file name sent with the upload: the host keeps only its extension, so anything that is
// not a plain letter, digit, dot, dash or underscore is replaced; the extension is kept as is.
QByteArray formFileName(const QString& name) {
    // A long name is shortened in its stem, so the extension the host keeps is the one checked.
    const auto dot = name.lastIndexOf('.');
    auto stem = dot > 0 ? name.left(dot) : name;
    auto extension = dot > 0 ? name.mid(dot) : QString();
    // The extension is kept whole, however long: it is what the host stores and what was checked.
    const auto shortened = stem.left(qMax<qsizetype>(1, 200 - extension.size())) + extension;
    QByteArray out;
    for (const auto c : shortened) out.append(c.unicode() < 0x80 && (c.isLetterOrNumber() || c == '.' || c == '-' || c == '_') ? char(c.unicode()) : '_');
    return out.isEmpty() ? QByteArray("upload") : out;
}
QByteArray safeMime(const QString& mime) {
    for (const auto c : mime) if (c.unicode() <= 0x20 || c.unicode() >= 0x7f || c == '"' || c == ';') return "application/octet-stream";
    return mime.isEmpty() ? QByteArray("application/octet-stream") : mime.toLatin1();
}

class Worker {
public:
    explicit Worker(const QJsonObject& request) : request_(request), destination_(Destination::fromJson(request["destination"].toObject())),
          client_(destination_.settings.value("connectTimeoutMs").toInt(10000), destination_.settings.value("requestTimeoutMs").toInt(600000)) {
        userhash_ = request_.take("secrets").toObject().value(userhashKey()).toString();
    }
    ~Worker() { userhash_.fill(QChar('\0')); }
    QJsonObject run(Error& error, bool& uncertain) {
        const auto method = request_.value("method").toString();
        provider_ = destination_.providerId;
        if (!isCatboxFamily(provider_)) { error = {"catbox_protocol", putgd::strings::storage::catbox_worker_main::request_is_not_a_catbox(), {}}; return {}; }
        if (auto e = validateSettings(provider_, destination_.settings)) { error = e; return {}; }
        if (!userhash_.isEmpty() && (provider_ != catboxId || !validUserhash(userhash_))) { error = {"catbox_protocol", putgd::strings::storage::catbox_worker_main::the_request_carried_an_unusable(), {}}; return {}; }
        if (method == "upload") return upload(error, uncertain);
        if (method == "remove") return remove(error, uncertain);
        if (method == "testDestination") return testDestination(error);
        error = {"catbox_protocol", putgd::strings::storage::common::unsupported_worker_method(), {}};
        return {};
    }
private:
    QString service() const { return serviceName(provider_); }
    // Reply text a message may quote. A host that repeats the userhash it was sent never gets
    // it into a message, History or a log: it is replaced before the text is shortened.
    QString said(const Exchange& r) const {
        auto text = r.text();
        if (!userhash_.isEmpty()) text.replace(userhash_, QStringLiteral("[userhash]"), Qt::CaseInsensitive);
        return quotable(text);
    }
    QUrl api() const { return QUrl(destination_.settings.value("apiUrl").toString(), QUrl::StrictMode); }
    // A refusal the host answered with, quoting what it said where that is short, plain text.
    Error refusal(const Exchange& r, const QString& stage) const {
        const auto said = this->said(r);
        const QJsonObject details{{"requestStage", stage}, {"httpStatus", r.status}};
        // The host's own words, when there are any, follow a colon as it wrote them.
        const bool quoted = !said.isEmpty();
        if (r.status == 413)
            return {"catbox_too_large", quoted ? putgd::strings::storage::catbox_worker_main::too_large_said(service(), said)
                                               : putgd::strings::storage::catbox_worker_main::too_large(service()), details};
        if (r.status == 429)
            return {"catbox_rate_limited", quoted ? putgd::strings::storage::catbox_worker_main::rate_limited_said(service(), said)
                                                  : putgd::strings::storage::catbox_worker_main::rate_limited(service()), details};
        if (r.status >= 500)
            return {"catbox_server_error", quoted ? putgd::strings::storage::catbox_worker_main::server_error_said(service(), r.status, said)
                                                  : putgd::strings::storage::catbox_worker_main::server_error(service(), r.status), details};
        return {"catbox_request_refused", quoted ? putgd::strings::storage::catbox_worker_main::refused_said(service(), r.status, said)
                                                 : putgd::strings::storage::catbox_worker_main::refused(service(), r.status), details};
    }
    QJsonObject upload(Error& error, bool& uncertain) {
        const auto artifact = Artifact::fromJson(request_.value("artifact").toObject());
        const auto reference = request_.value("objectReference").toObject();
        const auto fileName = request_.value("candidate").toString();
        if (reference.value("nonce").toString().isEmpty() || fileName.isEmpty()) { error = {"catbox_protocol", putgd::strings::storage::common::the_upload_request_is_incomplete(), {}}; return {}; }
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
        form.field("reqtype", "fileupload");
        if (provider_ == catboxId && !userhash_.isEmpty()) form.field("userhash", userhash_.toLatin1());
        const auto expiry = destination_.settings.value("expiry").toString(QStringLiteral("24h"));
        if (provider_ == litterboxId) form.field("time", expiry.toLatin1());
        form.file("fileToUpload", formFileName(fileName), safeMime(artifact.mime));
        Body body(form.before, artifact.path, artifact.bytes, form.after);
        form.before.fill('\0');
        if (!body.open(QIODevice::ReadOnly)) { error = {"artifact_invalid", putgd::strings::storage::common::couldnt_read_the_temporary_upload(), {}}; return {{"status", "failed"}}; }
        const auto sent = [&](qint64 bytes) { stdio.progress("uploading", qBound<qint64>(0, bytes - body.before(), artifact.bytes), artifact.bytes); };
        const auto r = client_.send("POST", api(), form.contentType(), &body, sent);
        const auto resend = [](const QString& message) {
            return putgd::strings::storage::common::two_sentences(message, putgd::strings::storage::catbox_worker_main::resend());
        };
        if (r.status == 0) {
            const QJsonObject details{{"requestStage", "upload"}, {"transport", r.detail}};
            if (!r.reached) {
                if (r.stopped) { error = stoppedError(); return {{"status", "failed"}}; }
                error = r.connected
                    ? recoveryError("catbox_upload_interrupted", strings::storage::catbox_worker_main::upload_interrupted(r.detail),
                                    strings::storage::recovery::retry_service(service()), details)
                    : Error{"catbox_connect_failed", putgd::strings::storage::catbox_worker_main::upload_unreachable(service(), r.detail), details};
                return {{"status", "failed"}};
            }
            uncertain = true;
            error = {"catbox_outcome_unknown", resend(putgd::strings::storage::catbox_worker_main::no_reply(r.detail)), details};
            return {{"status", "unknown"}};
        }
        if (r.status < 200 || r.status >= 300) {
            error = refusal(r, "upload");
            // A gateway that gave up, a redirect, or a server that failed once it had the
            // whole request doesn't say what was stored; a 4xx is a refusal.
            if (r.status == 408 || r.status == 502 || r.status == 504 || (r.status >= 300 && r.status < 400) || (r.status >= 500 && r.reached)) {
                uncertain = true;
                error.code = "catbox_outcome_unknown";
                error.message = resend(error.message);
                return {{"status", "unknown"}};
            }
            return {{"status", "failed"}};
        }
        if (r.cut) {
            uncertain = true;
            error = {"catbox_outcome_unknown", resend(putgd::strings::storage::catbox_worker_main::reply_cut(service(), r.status, r.detail)),
                     {{"requestStage", "response"}, {"httpStatus", r.status}, {"transport", r.detail}}};
            return {{"status", "unknown"}};
        }
        stdio.progress("finalizing", artifact.bytes, artifact.bytes);
        QString why;
        // Only a whole reply is read as a link: a long one cut to what put.gd keeps is not one.
        auto link = r.overflow ? QString() : acceptedLink(provider_, destination_.settings, r.text(), &why);
        if (r.overflow) why = putgd::strings::storage::catbox::the_reply_was_too_to();
        // A link that repeats the userhash would carry it wherever the link goes.
        if (!link.isEmpty() && !userhash_.isEmpty() && link.contains(userhash_, Qt::CaseInsensitive)) {
            link.clear();
            why = putgd::strings::storage::catbox_worker_main::the_link_repeated_the_userhash();
        }
        if (link.isEmpty()) {
            // The host answered with something other than a link put.gd trusts: the file may be
            // stored, but nothing from that reply is recorded, copied or shown as a link.
            uncertain = true;
            const auto said = this->said(r);
            error = {"catbox_response_unusable", resend(said.isEmpty() ? putgd::strings::storage::catbox_worker_main::link_untrusted(service(), r.status, why)
                                                          : putgd::strings::storage::catbox_worker_main::link_untrusted_said(service(), r.status, why, said)),
                     {{"requestStage", "response"}, {"httpStatus", r.status}, {"replyBytes", double(r.body.size())}}};
            return {{"status", "unknown"}};
        }
        StorageReceipt receipt;
        receipt.destination = destination_;
        receipt.directUrl = link;
        receipt.publicationId = request_.value("publicationId").toString();
        receipt.concurrencyToken = reference.value("nonce").toString();
        receipt.objectReference = {{"schemaVersion", 1}, {"nonce", reference["nonce"]}, {"url", link}, {"sha256", artifact.sha256}, {"bytes", double(artifact.bytes)}};
        if (provider_ == catboxId) receipt.objectReference["userhash"] = !userhash_.isEmpty();
        if (provider_ == litterboxId) {
            // The expiry this upload asked for (1h, 12h, 24h or 72h).
            receipt.objectReference["expiry"] = expiry;
            // Measured from the reply: Litterbox stored the file before it answered, so the link is gone
            // by then at the latest. History shows it as the link's expiry, which can't be renewed.
            receipt.objectReference["linkExpiresAt"] = QDateTime::currentDateTimeUtc().addSecs(expirySeconds(expiry)).toString(Qt::ISODateWithMs);
            receipt.objectReference["linkRenewable"] = false;
        }
        return {{"status", "uploaded"}, {"receipt", receipt.toJson()}};
    }
    // One deletefiles request with the userhash, after its intent is journaled.
    QJsonObject remove(Error& error, bool& uncertain) {
        const auto expected = StorageReceipt::fromJson(request_.value("receipt").toObject());
        auto progress = request_.value("progress").toObject();
        const auto target = expected.toJson();
        if (progress.contains("target") && progress["target"].toObject() != target) return {{"status", "changed"}, {"progress", progress}};
        progress["schemaVersion"] = 1;
        progress["target"] = target;
        const auto previousPhase = progress.value("phase");
        if (previousPhase.toString() == "done") return {{"status", "removed"}, {"progress", progress}};
        const auto name = fileNameOfLink(expected.objectReference.value("url").toString());
        if (provider_ != catboxId || !expected.objectReference.value("userhash").toBool() || name.isEmpty()) {
            error = {"delete_unsupported", putgd::strings::storage::catbox_worker_main::file_wasnt_uploaded_to_catbox(), {}};
            return {{"status", "unsupported_safe_removal"}, {"progress", progress}};
        }
        if (userhash_.isEmpty()) {
            error = {"credential_setup_required", putgd::strings::storage::catbox_worker_main::deleting_catbox_file_needs_the(), {}};
            return {{"status", "failed"}, {"progress", progress}};
        }
        if (cancelled.load()) { error = stoppedError(); return {{"status", "failed"}, {"progress", progress}}; }
        progress["phase"] = "delete_intent";
        if (auto e = stdio.checkpoint(progress)) { error = e; progress["phase"] = previousPhase; return {{"status", "failed"}, {"progress", progress}}; }
        Form form;
        form.field("reqtype", "deletefiles");
        form.field("userhash", userhash_.toLatin1());
        form.field("files", name.toLatin1());
        form.finish();
        Body body(form.before, {}, 0, form.after);
        form.before.fill('\0');
        body.open(QIODevice::ReadOnly);
        const auto r = client_.send("POST", api(), form.contentType(), &body);
        const QJsonObject details{{"requestStage", "delete"}, {"httpStatus", r.status}};
        if (r.status == 0) {
            if (!r.reached) {
                if (r.stopped) { error = stoppedError(); return {{"status", "failed"}, {"progress", progress}}; }
                error = {"catbox_connect_failed", putgd::strings::storage::catbox_worker_main::delete_unreachable(r.detail), details};
                return {{"status", "failed"}, {"progress", progress}};
            }
            uncertain = true;
            error = {"catbox_outcome_unknown", putgd::strings::storage::catbox_worker_main::delete_no_reply(r.detail), details};
            return {{"status", "unknown"}, {"progress", progress}};
        }
        if (r.cut || (r.status >= 500 && r.reached) || (r.status >= 300 && r.status < 400)) {
            uncertain = true;
            error = {"catbox_outcome_unknown", putgd::strings::storage::catbox_worker_main::catbox_didnt_confirm_the_deletion(r.status), details};
            return {{"status", "unknown"}, {"progress", progress}};
        }
        if (r.status < 200 || r.status >= 300) {
            error = refusal(r, "delete");
            if (r.status == 401 || r.status == 403 || r.status == 412)
                error.message = putgd::strings::storage::common::two_sentences(error.message, putgd::strings::storage::catbox_worker_main::check_userhash());
            return {{"status", "failed"}, {"progress", progress}};
        }
        // Only Catbox's own confirmation says the file went; any other 2xx reply leaves it unknown.
        if (r.overflow || r.text().trimmed().compare(QStringLiteral("Files successfully deleted."), Qt::CaseInsensitive) != 0) {
            uncertain = true;
            error = {"catbox_outcome_unknown", putgd::strings::storage::catbox_worker_main::catbox_answered_the_deletion_http(r.status), details};
            return {{"status", "unknown"}, {"progress", progress}};
        }
        progress["phase"] = "done";
        if (auto e = stdio.checkpoint(progress)) { error = e; return {{"status", "unknown"}, {"progress", progress}}; }
        return {{"status", "removed"}, {"progress", progress}};
    }
    // Uploads nothing: a GET of the service's site says whether it answers, and the stored
    // userhash's shape is checked. Catbox has no request that checks a userhash without
    // uploading or deleting, so the test says so instead of claiming more.
    QJsonObject testDestination(Error& error) {
        QUrl site = api();
        site.setPath(QStringLiteral("/"));
        site.setQuery(QString());
        const auto r = client_.send("GET", site, {}, nullptr);
        QJsonObject result{{"service", service()}, {"uploaded", false}};
        if (provider_ == catboxId)
            result["userhash"] = destination_.settings.value("useUserhash").toBool() ? (userhash_.isEmpty() ? QStringLiteral("missing") : QStringLiteral("format_ok")) : QStringLiteral("anonymous");
        if (provider_ == litterboxId) result["expiry"] = destination_.settings.value("expiry").toString(QStringLiteral("24h"));
        if (r.status == 0) {
            result["reachable"] = false;
            error = {"catbox_connect_failed", putgd::strings::storage::catbox_worker_main::test_unreachable(service(), r.detail), {{"transport", r.detail}}};
            return result;
        }
        result["reachable"] = r.status < 500;
        result["httpStatus"] = r.status;
        if (r.status >= 500) { error = {"catbox_server_error", putgd::strings::storage::catbox_worker_main::service_answered_with_a_server(service(), r.status), {{"httpStatus", r.status}}}; return result; }
        if (result["userhash"] == QStringLiteral("missing"))
            error = {"credential_setup_required", putgd::strings::storage::catbox_worker_main::catbox_answered_but_no_userhash(), {}};
        return result;
    }
    QJsonObject request_;
    Destination destination_;
    Client client_;
    QString provider_, userhash_;
};
}
}

int main(int argc, char** argv) {
    return putgd::catbox::stdio.run(argc, argv, "putgd-catbox-worker", putgd::buildManifestJson(), putgd::useHostCaBundle,
        [](QJsonObject& request, putgd::Error& error, bool& uncertain) {
            putgd::catbox::Worker worker(request);
            request = {};
            return worker.run(error, uncertain);
        });
}
