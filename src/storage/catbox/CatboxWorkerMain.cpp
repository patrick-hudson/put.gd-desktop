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
namespace putgd::catbox {
namespace {
constexpr qint64 maximumLine = 64 * 1024;
constexpr qsizetype maximumReplyBytes = 64 * 1024;
worker::Stdio stdio{maximumLine, "catbox"};
auto& cancelled = stdio.cancelled;
Error stoppedError() { return {"cancelled", "Upload cancelled", {}}; }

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
    case QNetworkReply::ConnectionRefusedError: return QStringLiteral("connection refused");
    case QNetworkReply::RemoteHostClosedError: return QStringLiteral("the server closed the connection");
    case QNetworkReply::HostNotFoundError: return QStringLiteral("host not found");
    case QNetworkReply::TimeoutError: return QStringLiteral("timed out");
    case QNetworkReply::SslHandshakeFailedError: return QStringLiteral("the TLS handshake failed (the certificate may not be trusted)");
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError: return QStringLiteral("the network is unavailable");
    case QNetworkReply::ContentReSendError: return QStringLiteral("the connection closed before the reply");
    case QNetworkReply::OperationCanceledError: return QStringLiteral("stopped");
    default: return QStringLiteral("network error %1").arg(int(error));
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
                       : out.deadline ? (out.connected ? QStringLiteral("no reply within the request timeout") : QStringLiteral("could not connect within the connect timeout"))
                                      : transportReason(failure);
        } else if (failure != QNetworkReply::NoError && !(out.status >= 400 && int(failure) > 200 && failure != QNetworkReply::ContentReSendError &&
                                                         failure != QNetworkReply::ProtocolUnknownError && failure != QNetworkReply::ProtocolFailure)) {
            // A status that is not itself an error, ended by a transport error: not a whole reply.
            out.cut = true;
            out.detail = failure == QNetworkReply::ContentReSendError ? QStringLiteral("the connection closed before the reply was complete") : transportReason(failure);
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
        if (!isCatboxFamily(provider_)) { error = {"catbox_protocol", "Request is not for a Catbox or Litterbox destination", {}}; return {}; }
        if (auto e = validateSettings(provider_, destination_.settings)) { error = e; return {}; }
        if (!userhash_.isEmpty() && (provider_ != catboxId || !validUserhash(userhash_))) { error = {"catbox_protocol", "The request carried an unusable userhash", {}}; return {}; }
        if (method == "upload") return upload(error, uncertain);
        if (method == "remove") return remove(error, uncertain);
        if (method == "testDestination") return testDestination(error);
        error = {"catbox_protocol", "Unsupported worker method", {}};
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
        const auto suffix = said.isEmpty() ? QStringLiteral(".") : ": " + said;
        if (r.status == 413) return {"catbox_too_large", QString("%1 says the file is too large (HTTP 413)%2").arg(service(), suffix), details};
        if (r.status == 429) return {"catbox_rate_limited", QString("%1 is limiting requests (HTTP 429)%2 Wait before retrying.").arg(service(), suffix), details};
        if (r.status >= 500) return {"catbox_server_error", QString("%1 failed to handle the request (HTTP %2)%3").arg(service()).arg(r.status).arg(suffix), details};
        return {"catbox_request_refused", QString("%1 refused the request (HTTP %2)%3").arg(service()).arg(r.status).arg(suffix), details};
    }
    QJsonObject upload(Error& error, bool& uncertain) {
        const auto artifact = Artifact::fromJson(request_.value("artifact").toObject());
        const auto reference = request_.value("objectReference").toObject();
        const auto fileName = request_.value("candidate").toString();
        if (reference.value("nonce").toString().isEmpty() || fileName.isEmpty()) { error = {"catbox_protocol", "The upload request is incomplete", {}}; return {}; }
        stdio.progress("preparing", 0, artifact.bytes);
        // The saved copy is checked before it goes out: a changed file is never uploaded.
        {
            QFile file(artifact.path);
            QCryptographicHash hash(QCryptographicHash::Sha256);
            if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file)) {
                error = {"artifact_invalid", "The temporary file for this upload is missing, so the upload didn't start. Capture or select the file again.", {}};
                return {{"status", "failed"}};
            }
            if (file.size() != artifact.bytes || QString::fromLatin1(hash.result().toHex()) != artifact.sha256) {
                error = {"artifact_changed", "The temporary file changed before it could be uploaded, so the upload didn't start. Capture or select the file again.", {}};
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
        if (!body.open(QIODevice::ReadOnly)) { error = {"artifact_invalid", "Couldn't read the temporary upload file. Capture or select the file again.", {}}; return {{"status", "failed"}}; }
        const auto sent = [&](qint64 bytes) { stdio.progress("uploading", qBound<qint64>(0, bytes - body.before(), artifact.bytes), artifact.bytes); };
        const auto r = client_.send("POST", api(), form.contentType(), &body, sent);
        static const QString resend = QStringLiteral(" The file may already be on the host. put.gd can't check, so Retry upload sends it again and may leave a second copy.");
        if (r.status == 0) {
            const QJsonObject details{{"requestStage", "upload"}, {"transport", r.detail}};
            if (!r.reached) {
                if (r.stopped) { error = stoppedError(); return {{"status", "failed"}}; }
                error = {r.connected ? "catbox_upload_interrupted" : "catbox_connect_failed",
                         r.connected ? "The connection ended before the upload finished sending (" + r.detail + "), so nothing was stored. Select Retry upload when " + service() + " is reachable."
                                     : "Couldn't reach " + service() + " (" + r.detail + "), so the upload didn't start. Check your network.", details};
                return {{"status", "failed"}};
            }
            uncertain = true;
            error = {"catbox_outcome_unknown", "The upload was sent, but no reply arrived (" + r.detail + ")." + resend, details};
            return {{"status", "unknown"}};
        }
        if (r.status < 200 || r.status >= 300) {
            error = refusal(r, "upload");
            // A gateway that gave up, a redirect, or a server that failed once it had the
            // whole request doesn't say what was stored; a 4xx is a refusal.
            if (r.status == 408 || r.status == 502 || r.status == 504 || (r.status >= 300 && r.status < 400) || (r.status >= 500 && r.reached)) {
                uncertain = true;
                error.code = "catbox_outcome_unknown";
                error.message += resend;
                return {{"status", "unknown"}};
            }
            return {{"status", "failed"}};
        }
        if (r.cut) {
            uncertain = true;
            error = {"catbox_outcome_unknown", QString("%1's reply was cut off (HTTP %2, %3).").arg(service()).arg(r.status).arg(r.detail) + resend,
                     {{"requestStage", "response"}, {"httpStatus", r.status}, {"transport", r.detail}}};
            return {{"status", "unknown"}};
        }
        stdio.progress("finalizing", artifact.bytes, artifact.bytes);
        QString why;
        // Only a whole reply is read as a link: a long one cut to what put.gd keeps is not one.
        auto link = r.overflow ? QString() : acceptedLink(provider_, destination_.settings, r.text(), &why);
        if (r.overflow) why = QStringLiteral("the reply was too long to be a link");
        // A link that repeats the userhash would carry it wherever the link goes.
        if (!link.isEmpty() && !userhash_.isEmpty() && link.contains(userhash_, Qt::CaseInsensitive)) {
            link.clear();
            why = QStringLiteral("the link repeated the userhash");
        }
        if (link.isEmpty()) {
            // The host answered with something other than a link put.gd trusts: the file may be
            // stored, but nothing from that reply is recorded, copied or shown as a link.
            uncertain = true;
            const auto said = this->said(r);
            error = {"catbox_response_unusable", QString("%1 answered the upload (HTTP %2), but not with a link put.gd trusts (%3)%4").arg(service()).arg(r.status).arg(why)
                         .arg(said.isEmpty() ? QStringLiteral(".") : ": " + said + ".") + resend,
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
            // Measured from when the request started: the file is gone by then at the latest.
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
            error = {"delete_unsupported", "This file wasn't uploaded to Catbox with a userhash, so it can't be deleted.", {}};
            return {{"status", "unsupported_safe_removal"}, {"progress", progress}};
        }
        if (userhash_.isEmpty()) {
            error = {"credential_setup_required", "Deleting this Catbox file needs the userhash it was uploaded with. Enter it in Destinations, then select Retry deletion.", {}};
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
                error = {"catbox_connect_failed", "Couldn't reach Catbox (" + r.detail + "), so nothing was deleted. Select Retry deletion when Catbox is reachable.", details};
                return {{"status", "failed"}, {"progress", progress}};
            }
            uncertain = true;
            error = {"catbox_outcome_unknown", "The deletion was sent, but no reply arrived (" + r.detail + "). The file may already be deleted. Select Retry deletion to try again.", details};
            return {{"status", "unknown"}, {"progress", progress}};
        }
        if (r.cut || (r.status >= 500 && r.reached) || (r.status >= 300 && r.status < 400)) {
            uncertain = true;
            error = {"catbox_outcome_unknown", QString("Catbox didn't confirm the deletion (HTTP %1). The file may already be deleted. Select Retry deletion to try again.").arg(r.status), details};
            return {{"status", "unknown"}, {"progress", progress}};
        }
        if (r.status < 200 || r.status >= 300) {
            error = refusal(r, "delete");
            if (r.status == 401 || r.status == 403 || r.status == 412)
                error.message += " Check that the userhash in Destinations is the one this file was uploaded with.";
            return {{"status", "failed"}, {"progress", progress}};
        }
        // Only Catbox's own confirmation says the file went; any other 2xx reply leaves it unknown.
        if (r.overflow || r.text().trimmed().compare(QStringLiteral("Files successfully deleted."), Qt::CaseInsensitive) != 0) {
            uncertain = true;
            error = {"catbox_outcome_unknown", QString("Catbox answered the deletion (HTTP %1) without confirming it. The file may still be there. Select Retry deletion to try again.").arg(r.status), details};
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
            error = {"catbox_connect_failed", "Couldn't reach " + service() + " (" + r.detail + "). Check your network and try again.", {{"transport", r.detail}}};
            return result;
        }
        result["reachable"] = r.status < 500;
        result["httpStatus"] = r.status;
        if (r.status >= 500) { error = {"catbox_server_error", QString("%1 answered with a server error (HTTP %2). Try again later.").arg(service()).arg(r.status), {{"httpStatus", r.status}}}; return result; }
        if (result["userhash"] == QStringLiteral("missing"))
            error = {"credential_setup_required", "Catbox answered, but no userhash is stored for this destination. Enter it and select Save to keychain or Use for this session, or choose Anonymous under Uploads.", {}};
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
