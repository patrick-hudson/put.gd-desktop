#include "ImgurBrowser.h"
#include "core/HostEnvironment.h"
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrl>
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <thread>
#include <vector>
#include "putgd/strings/storage.h"

namespace putgd::imgur {
namespace {
constexpr qsizetype maximumMessage = 16 * 1024 * 1024;
// The page hook: wraps XHR and fetch and reports every api.imgur.com/3/album and /3/upload exchange
// through `report`, the channel the driver gives it. It reads only what Imgur's own page sends and
// receives for those calls, and never changes a request.
const char* hookSource = R"JS((report) => {
  const send = (o) => { try { report(JSON.stringify(o)); } catch (e) {} };
  const watched = (u) => /^https:\/\/api\.imgur\.com\/3\/(album|upload)/.test(String(u)) || /\/3\/(album|upload)(\/|\?|$)/.test(String(u)) && location.hostname === '127.0.0.1';
  const X = XMLHttpRequest.prototype, open = X.open, header = X.setRequestHeader, post = X.send;
  X.open = function (m, u) { this.__putgd = { m: String(m), u: String(u), a: '' }; return open.apply(this, arguments); };
  X.setRequestHeader = function (k, v) { if (this.__putgd && /^authorization$/i.test(k)) this.__putgd.a = String(v); return header.apply(this, arguments); };
  X.send = function () {
    const r = this.__putgd;
    // Each call is reported as it starts (p: 'start') and again with its answer.
    if (r && watched(r.u)) send({ m: r.m, u: r.u, p: 'start', a: r.a });
    if (r && watched(r.u)) this.addEventListener('loadend', () => {
      let b = ''; try { b = typeof this.responseText === 'string' ? this.responseText.slice(0, 65536) : ''; } catch (e) {}
      send({ m: r.m, u: r.u, s: this.status, b, a: r.a });
    });
    return post.apply(this, arguments);
  };
  const F = window.fetch;
  if (F) window.fetch = function (input, init) {
    const u = String((input && input.url) || input), m = String((init && init.method) || (input && input.method) || 'GET');
    let a = ''; try { a = new Headers((init && init.headers) || (input && input.headers) || {}).get('authorization') || ''; } catch (e) {}
    if (watched(u)) send({ m, u, p: 'start', a });
    const p = F.apply(this, arguments);
    if (watched(u)) p.then((res) => res.clone().text().then((b) => send({ m, u, s: res.status, b: b.slice(0, 65536), a }))).catch(() => send({ m, u, s: 0, b: '', a }));
    return p;
  };
})JS";

QString homeOf(const QProcessEnvironment& env) { const auto home = env.value("HOME"); return home.isEmpty() ? QDir::homePath() : home; }
QString dataHome(const QProcessEnvironment& env) {
    const auto xdg = env.value("XDG_DATA_HOME");
    return xdg.startsWith('/') ? xdg : homeOf(env) + "/.local/share";
}
bool privateFolder(const QString& path) {
    if (!QDir().mkpath(path)) return false;
    return QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
}
QByteArray compact(const QJsonObject& value) { return QJsonDocument(value).toJson(QJsonDocument::Compact); }

// ---- Chromium: the DevTools protocol over fds 3 and 4 ----
class CdpSession final : public Session {
public:
    int toBrowser = -1, fromBrowser = -1;
    ~CdpSession() override { close(); if (toBrowser >= 0) ::close(toBrowser); if (fromBrowser >= 0) ::close(fromBrowser); }
    bool begin(Error& error) {
        // The first page, attached flat so its commands carry its sessionId.
        const auto targets = command("Target.getTargets", {}, {}, 15000, error);
        if (error) return false;
        QString target;
        bool created = false;
        for (const auto& value : targets.value("targetInfos").toArray())
            if (value.toObject().value("type").toString() == "page") { target = value.toObject().value("targetId").toString(); break; }
        if (target.isEmpty()) {
            const auto made = command("Target.createTarget", {{"url", "about:blank"}}, {}, 15000, error);
            if (error) return false;
            target = made.value("targetId").toString();
            created = true;
        }
        const auto attached = command("Target.attachToTarget", {{"targetId", target}, {"flatten", true}}, {}, 15000, error);
        if (error) return false;
        page_ = attached.value("sessionId").toString();
        // A tab put.gd opened in Vivaldi, which starts with no page of its own, answers nothing else until it
        // navigates (measured on 8.3, native and Flatpak).
        if (created) { command("Page.navigate", {{"url", "about:blank"}}, page_, 15000, error); if (error) return false; }
        for (const auto* method : {"Page.enable", "Runtime.enable"}) { command(method, {}, page_, 15000, error); if (error) return false; }
        command("Runtime.addBinding", {{"name", "putgdReport"}}, page_, 15000, error);
        if (error) return false;
        command("Page.addScriptToEvaluateOnNewDocument", {{"source", QString("(%1)((s) => window.putgdReport(s));").arg(QString::fromUtf8(hookSource))}}, page_, 15000, error);
        if (error) return false;
        if (options_.allowList) { command("Fetch.enable", {{"patterns", QJsonArray{QJsonObject{{"urlPattern", "*"}}}}}, page_, 15000, error); if (error) return false; }
        return true;
    }
    bool navigate(const QString& url, Error& error) override {
        const auto r = command("Page.navigate", {{"url", url}}, page_, 30000, error);
        if (!error && !r.value("errorText").toString().isEmpty())
            error = {"imgur_unreachable", putgd::strings::storage::imgur_browser::the_browser_couldnt_open_imgur(), {}};
        return !error;
    }
    QString evaluate(const QString& expression, int timeoutMs, Error& error) override {
        const auto r = command("Runtime.evaluate", {{"expression", expression}, {"returnByValue", true}, {"awaitPromise", true}}, page_, timeoutMs, error);
        if (error) return {};
        if (r.contains("exceptionDetails")) { error = {"imgur_layout_changed", putgd::strings::storage::imgur_browser::imgurs_page_didnt_run_put(), {}}; return {}; }
        return r.value("result").toObject().value("value").toString();
    }
    bool setFile(const QString& selector, const QString& path, Error& error) override {
        const auto r = command("Runtime.evaluate", {{"expression", QString("document.querySelector(%1)").arg(QString::fromUtf8(QJsonDocument(QJsonArray{selector}).toJson(QJsonDocument::Compact)).mid(1).chopped(1))}}, page_, 15000, error);
        if (error) return false;
        const auto object = r.value("result").toObject().value("objectId").toString();
        if (object.isEmpty()) { error = {"imgur_layout_changed", putgd::strings::storage::imgur_browser::imgurs_upload_page_has_no(), {}}; return false; }
        command("DOM.setFileInputFiles", {{"files", QJsonArray{path}}, {"objectId", object}}, page_, 15000, error);
        return !error;
    }
    bool pump(int ms) override {
        QElapsedTimer timer; timer.start();
        do {
            if (cancelled() || gone_) return false;
            QJsonObject message;
            if (!next(message, std::max<qint64>(0, ms - timer.elapsed()))) continue;
            dispatch(message);
        } while (timer.elapsed() < ms);
        return !gone_ && !cancelled();
    }
protected:
    void requestClose() override {
        if (gone_) return;
        // The browser answers, or the pipe closes as it goes; either ends this.
        const int id = send("Browser.close", {}, {});
        QElapsedTimer timer; timer.start();
        while (!gone_ && timer.elapsed() < 2000) { QJsonObject m; if (next(m, 200) && m.value("id").toInt() == id) break; }
    }
private:
    QString page_;
    int nextId_ = 1;
    QByteArray buffer_;
    int send(const QString& method, const QJsonObject& params, const QString& session) {
        QJsonObject message{{"id", nextId_}, {"method", method}, {"params", params}};
        if (!session.isEmpty()) message["sessionId"] = session;
        auto bytes = compact(message);
        bytes.append('\0');
        // Bounded: a browser that stops reading for 10 s, or a cancel, ends the session.
        qsizetype written = 0;
        QElapsedTimer waited; waited.start();
        while (written < bytes.size() && !gone_) {
            const auto n = ::write(toBrowser, bytes.constData() + written, size_t(bytes.size() - written));
            if (n > 0) { written += n; continue; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno == EAGAIN && waited.elapsed() < 10000 && !cancelled()) { pollfd p{toBrowser, POLLOUT, 0}; ::poll(&p, 1, 250); continue; }
            gone_ = true;
        }
        return nextId_++;
    }
    // The next whole message, within `ms`.
    bool next(QJsonObject& message, qint64 ms) {
        QElapsedTimer timer; timer.start();
        for (;;) {
            if (const auto end = buffer_.indexOf('\0'); end >= 0) {
                message = QJsonDocument::fromJson(buffer_.left(end)).object();
                buffer_.remove(0, end + 1);
                return true;
            }
            if (gone_ || buffer_.size() > maximumMessage) { gone_ = true; return false; }
            const auto left = ms - timer.elapsed();
            if (left <= 0) return false;
            pollfd p{fromBrowser, POLLIN, 0};
            const int ready = ::poll(&p, 1, int(std::min<qint64>(left, 250)));
            if (cancelled()) return false;
            if (ready <= 0) continue;
            char chunk[65536];
            const auto n = ::read(fromBrowser, chunk, sizeof chunk);
            if (n > 0) buffer_.append(chunk, qsizetype(n));
            else if (n == 0 || (errno != EINTR && errno != EAGAIN)) gone_ = true;
        }
    }
    void dispatch(const QJsonObject& message) {
        const auto method = message.value("method").toString();
        const auto params = message.value("params").toObject();
        if (method == "Fetch.requestPaused") {
            const QUrl url(params.value("request").toObject().value("url").toString());
            const auto id = params.value("requestId").toString();
            if (this->allowed(url)) send("Fetch.continueRequest", {{"requestId", id}}, message.value("sessionId").toString());
            else send("Fetch.failRequest", {{"requestId", id}, {"errorReason", "BlockedByClient"}}, message.value("sessionId").toString());
        } else if (method == "Runtime.bindingCalled" && params.value("name").toString() == "putgdReport") {
            const auto report = QJsonDocument::fromJson(params.value("payload").toString().toUtf8()).object();
            if (!report.isEmpty() && reports.size() < 200) reports.append(report);
        } else if (method == "Target.detachedFromTarget" && message.value("params").toObject().value("sessionId").toString() == page_) {
            gone_ = true;
        } else if (method == "Inspector.detached" || method == "Target.targetDestroyed") {
            if (method == "Inspector.detached") gone_ = true;
        }
    }
    QJsonObject command(const QString& method, const QJsonObject& params, const QString& session, int timeoutMs, Error& error) {
        const int id = send(method, params, session);
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < timeoutMs) {
            QJsonObject message;
            if (!next(message, timeoutMs - timer.elapsed())) {
                if (gone_) break;
                if (cancelled()) { error = {"cancelled", putgd::strings::storage::common::upload_cancelled(), {}}; return {}; }
                continue;
            }
            if (message.value("id").toInt() == id) {
                if (message.contains("error")) {
                    // The browser's own words may repeat what a step was given; only the step's name goes out.
                    error = {"imgur_browser_failed", putgd::strings::storage::imgur_browser::the_browser_refused_a_step(), {{"step", method}}};
                    return {};
                }
                return message.value("result").toObject();
            }
            dispatch(message);
        }
        error = gone_ ? Error{"imgur_browser_closed", putgd::strings::storage::imgur_browser::the_browser_closed_before_the(), {{"step", method}}}
                      : Error{"imgur_browser_timeout", putgd::strings::storage::imgur_browser::the_browser_didnt_answer_in(), {{"step", method}}};
        return {};
    }
};

// ---- Firefox: WebDriver BiDi over a loopback WebSocket (RFC 6455, client side, text frames) ----
class WebSocket {
public:
    bool open(const QUrl& url, Error& error) {
        socket_.connectToHost(QHostAddress::LocalHost, quint16(url.port()));
        if (!socket_.waitForConnected(10000)) { error = {"imgur_browser_failed", putgd::strings::storage::imgur_browser::couldnt_connect_to_firefoxs_automation(), {}}; return false; }
        QByteArray nonce(16, Qt::Uninitialized);
        for (auto& b : nonce) b = char(QRandomGenerator::system()->bounded(256));
        const auto key = nonce.toBase64();
        const QByteArray request = "GET " + url.path().toUtf8() + " HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(url.port()) +
            "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
        socket_.write(request);
        socket_.waitForBytesWritten(5000);
        QElapsedTimer timer; timer.start();
        while (!buffer_.contains("\r\n\r\n") && timer.elapsed() < 10000 && buffer_.size() < 16384) {
            if (!socket_.waitForReadyRead(500)) { if (socket_.state() != QAbstractSocket::ConnectedState) break; continue; }
            buffer_ += socket_.readAll();
        }
        const auto end = buffer_.indexOf("\r\n\r\n");
        const auto head = buffer_.left(end);
        const auto accept = QCryptographicHash::hash(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", QCryptographicHash::Sha1).toBase64();
        if (end < 0 || !head.startsWith("HTTP/1.1 101") || !head.toLower().contains("sec-websocket-accept: " + accept.toLower())) {
            error = {"imgur_browser_failed", putgd::strings::storage::imgur_browser::firefoxs_automation_port_didnt_accept(), {}};
            return false;
        }
        buffer_.remove(0, end + 4);
        return true;
    }
    bool sendText(const QByteArray& payload) {
        QByteArray frame;
        frame.append(char(0x81));
        const auto n = payload.size();
        if (n < 126) frame.append(char(0x80 | n));
        else if (n < 65536) { frame.append(char(0x80 | 126)); frame.append(char((n >> 8) & 0xff)); frame.append(char(n & 0xff)); }
        else { frame.append(char(0x80 | 127)); for (int i = 7; i >= 0; --i) frame.append(char((quint64(n) >> (8 * i)) & 0xff)); }
        QByteArray mask(4, Qt::Uninitialized);
        for (auto& b : mask) b = char(QRandomGenerator::system()->bounded(256));
        frame += mask;
        QByteArray masked = payload;
        for (qsizetype i = 0; i < masked.size(); ++i) masked[i] = char(masked[i] ^ mask[i % 4]);
        frame += masked;
        socket_.write(frame);
        return socket_.waitForBytesWritten(5000) || socket_.bytesToWrite() == 0;
    }
    // One whole text message within `ms`; false on timeout or close (closed() then says so).
    bool next(QByteArray& message, qint64 ms, const std::function<bool()>& stop) {
        QElapsedTimer timer; timer.start();
        for (;;) {
            if (takeFrame(message)) return true;
            if (closed_) return false;
            const auto left = ms - timer.elapsed();
            if (left <= 0 || (stop && stop())) return false;
            if (!socket_.waitForReadyRead(int(std::min<qint64>(left, 250)))) {
                if (socket_.state() != QAbstractSocket::ConnectedState) closed_ = true;
                continue;
            }
            buffer_ += socket_.readAll();
            if (buffer_.size() > maximumMessage + 16) closed_ = true;
        }
    }
    bool closed() const { return closed_; }
    void close() { socket_.abort(); closed_ = true; }
private:
    QTcpSocket socket_;
    QByteArray buffer_, partial_;
    bool closed_ = false;
    bool takeFrame(QByteArray& message) {
        for (;;) {
            if (buffer_.size() < 2) return false;
            const auto b0 = quint8(buffer_[0]), b1 = quint8(buffer_[1]);
            const bool fin = b0 & 0x80, masked = b1 & 0x80;
            const int opcode = b0 & 0x0f;
            quint64 length = b1 & 0x7f;
            qsizetype at = 2;
            if (length == 126) { if (buffer_.size() < 4) return false; length = (quint64(quint8(buffer_[2])) << 8) | quint8(buffer_[3]); at = 4; }
            else if (length == 127) { if (buffer_.size() < 10) return false; length = 0; for (int i = 0; i < 8; ++i) length = (length << 8) | quint8(buffer_[2 + i]); at = 10; }
            if (length > quint64(maximumMessage)) { closed_ = true; return false; }
            QByteArray key;
            if (masked) { if (buffer_.size() < at + 4) return false; key = buffer_.mid(at, 4); at += 4; }
            if (quint64(buffer_.size() - at) < length) return false;
            auto payload = buffer_.mid(at, qsizetype(length));
            buffer_.remove(0, at + qsizetype(length));
            if (masked) for (qsizetype i = 0; i < payload.size(); ++i) payload[i] = char(payload[i] ^ key[i % 4]);
            if (opcode == 0x8) { closed_ = true; return false; }
            if (opcode == 0x9) { pong(payload); continue; }
            if (opcode == 0xA) continue;
            if (opcode == 0x1 || opcode == 0x0) {
                partial_ += payload;
                if (partial_.size() > maximumMessage) { closed_ = true; return false; }
                if (fin) { message = partial_; partial_.clear(); return true; }
                continue;
            }
            continue;
        }
    }
    void pong(const QByteArray& payload) {
        QByteArray frame;
        frame.append(char(0x8A));
        frame.append(char(0x80 | std::min<qsizetype>(payload.size(), 125)));
        const QByteArray mask(4, '\0');
        frame += mask + payload.left(125);
        socket_.write(frame);
    }
};

class BidiSession final : public Session {
public:
    int errorPipe = -1;
    ~BidiSession() override {
        close();
        // The browser's group is gone, so its stderr has reached its end and the drain stops.
        if (drain_.joinable()) drain_.join();
        if (errorPipe >= 0) ::close(errorPipe);
    }
    bool begin(Error& error) {
        // Firefox prints "WebDriver BiDi listening on ws://127.0.0.1:<port>" once it is ready.
        QByteArray err;
        QElapsedTimer timer; timer.start();
        static const QRegularExpression listening(QStringLiteral("WebDriver BiDi listening on (ws://127\\.0\\.0\\.1:\\d+)"));
        QString address;
        while (timer.elapsed() < 45000 && address.isEmpty()) {
            if (cancelled()) { error = {"cancelled", putgd::strings::storage::common::upload_cancelled(), {}}; return false; }
            pollfd p{errorPipe, POLLIN, 0};
            if (::poll(&p, 1, 250) <= 0) continue;
            char chunk[4096];
            const auto n = ::read(errorPipe, chunk, sizeof chunk);
            if (n <= 0) break;
            err.append(chunk, qsizetype(n));
            if (err.size() > 65536) err = err.right(16384);
            if (const auto m = listening.match(QString::fromUtf8(err)); m.hasMatch()) address = m.captured(1);
        }
        if (address.isEmpty()) {
            error = err.contains("already running")
                ? Error{"imgur_browser_profile_busy", putgd::strings::storage::imgur_browser::firefox_is_already_put_gds(), {}}
                : Error{"imgur_browser_failed", putgd::strings::storage::imgur_browser::firefox_didnt_start_its_automation(), {}};
            return false;
        }
        // From here on Firefox's stderr is read and dropped, so its output can never fill the pipe and block it.
        ::fcntl(errorPipe, F_SETFL, ::fcntl(errorPipe, F_GETFL) & ~O_NONBLOCK);
        drain_ = std::thread([fd = errorPipe] { char chunk[4096]; while (::read(fd, chunk, sizeof chunk) > 0) {} });
        if (!socket_.open(QUrl(address + "/session"), error)) return false;
        command("session.new", {{"capabilities", QJsonObject{}}}, 20000, error);
        if (error) return false;
        const auto tree = command("browsingContext.getTree", {}, 15000, error);
        if (error) return false;
        const auto contexts = tree.value("contexts").toArray();
        context_ = contexts.isEmpty() ? QString() : contexts.first().toObject().value("context").toString();
        if (context_.isEmpty()) { error = {"imgur_browser_failed", putgd::strings::storage::imgur_browser::firefox_opened_no_window_put(), {}}; return false; }
        command("session.subscribe", {{"events", QJsonArray{"script.message", "network.beforeRequestSent", "browsingContext.contextDestroyed"}}}, 15000, error);
        if (error) return false;
        command("script.addPreloadScript", {{"functionDeclaration", QString::fromUtf8(hookSource)}, {"arguments", QJsonArray{QJsonObject{{"type", "channel"}, {"value", QJsonObject{{"channel", "putgd"}}}}}}}, 15000, error);
        if (error) return false;
        if (options_.allowList) { command("network.addIntercept", {{"phases", QJsonArray{"beforeRequestSent"}}}, 15000, error); if (error) return false; }
        return true;
    }
    bool navigate(const QString& url, Error& error) override {
        command("browsingContext.navigate", {{"context", context_}, {"url", url}, {"wait", "none"}}, 30000, error);
        if (error && error.details.value("bidi").toString() == "unknown error") error = {"imgur_unreachable", putgd::strings::storage::imgur_browser::the_browser_couldnt_open_imgur(), {}};
        return !error;
    }
    QString evaluate(const QString& expression, int timeoutMs, Error& error) override {
        const auto r = command("script.evaluate", {{"expression", expression}, {"target", QJsonObject{{"context", context_}}}, {"awaitPromise", true}, {"resultOwnership", "none"}}, timeoutMs, error);
        if (error) return {};
        if (r.value("type").toString() != "success") { error = {"imgur_layout_changed", putgd::strings::storage::imgur_browser::imgurs_page_didnt_run_put(), {}}; return {}; }
        return r.value("result").toObject().value("value").toString();
    }
    bool setFile(const QString& selector, const QString& path, Error& error) override {
        const auto r = command("script.evaluate", {{"expression", QString("document.querySelector(%1)").arg(QString::fromUtf8(QJsonDocument(QJsonArray{selector}).toJson(QJsonDocument::Compact)).mid(1).chopped(1))},
                                                    {"target", QJsonObject{{"context", context_}}}, {"awaitPromise", false}, {"resultOwnership", "root"}}, 15000, error);
        if (error) return false;
        const auto shared = r.value("result").toObject().value("sharedId").toString();
        if (shared.isEmpty()) { error = {"imgur_layout_changed", putgd::strings::storage::imgur_browser::imgurs_upload_page_has_no(), {}}; return false; }
        command("input.setFiles", {{"context", context_}, {"element", QJsonObject{{"sharedId", shared}}}, {"files", QJsonArray{path}}}, 15000, error);
        return !error;
    }
    bool pump(int ms) override {
        QElapsedTimer timer; timer.start();
        do {
            if (cancelled() || gone_) return false;
            QByteArray raw;
            if (!socket_.next(raw, std::max<qint64>(0, ms - timer.elapsed()), [this] { return cancelled(); })) { if (socket_.closed()) gone_ = true; continue; }
            dispatch(QJsonDocument::fromJson(raw).object());
        } while (timer.elapsed() < ms);
        return !gone_ && !cancelled();
    }
protected:
    void requestClose() override {
        if (gone_ || socket_.closed()) return;
        const int id = send("browser.close", {});
        QElapsedTimer timer; timer.start();
        while (!socket_.closed() && timer.elapsed() < 2000) { QByteArray raw; if (socket_.next(raw, 200, {}) && QJsonDocument::fromJson(raw).object().value("id").toInt() == id) break; }
        socket_.close();
    }
private:
    WebSocket socket_;
    std::thread drain_;
    QString context_;
    int nextId_ = 1;
    int send(const QString& method, const QJsonObject& params) {
        if (!socket_.sendText(compact({{"id", nextId_}, {"method", method}, {"params", params}}))) gone_ = true;
        return nextId_++;
    }
    void dispatch(const QJsonObject& message) {
        const auto method = message.value("method").toString();
        const auto params = message.value("params").toObject();
        if (method == "network.beforeRequestSent" && params.value("isBlocked").toBool()) {
            const auto request = params.value("request").toObject();
            const QUrl url(request.value("url").toString());
            send(this->allowed(url) ? QStringLiteral("network.continueRequest") : QStringLiteral("network.failRequest"), {{"request", request.value("request").toString()}});
        } else if (method == "script.message" && params.value("channel").toString() == "putgd") {
            const auto report = QJsonDocument::fromJson(params.value("data").toObject().value("value").toString().toUtf8()).object();
            if (!report.isEmpty() && reports.size() < 200) reports.append(report);
        } else if (method == "browsingContext.contextDestroyed" && params.value("context").toString() == context_) {
            gone_ = true;
        }
    }
    QJsonObject command(const QString& method, const QJsonObject& params, int timeoutMs, Error& error) {
        const int id = send(method, params);
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < timeoutMs) {
            QByteArray raw;
            if (!socket_.next(raw, timeoutMs - timer.elapsed(), [this] { return cancelled(); })) {
                if (socket_.closed()) { gone_ = true; break; }
                if (cancelled()) { error = {"cancelled", putgd::strings::storage::common::upload_cancelled(), {}}; return {}; }
                continue;
            }
            const auto message = QJsonDocument::fromJson(raw).object();
            if (message.value("id").toInt() == id && message.contains("type")) {
                if (message.value("type").toString() == "error") {
                    // The browser's own words may repeat what a step was given; only the step and the error kind go out.
                    static const QStringList kinds{"invalid argument", "no such element", "no such frame", "unknown command", "unknown error", "unsupported operation", "invalid session id", "no such node", "no such script", "no such intercept", "no such request", "unable to set file input"};
                    const auto kind = message.value("error").toString();
                    error = {"imgur_browser_failed", putgd::strings::storage::imgur_browser::the_browser_refused_a_step(), {{"step", method}, {"bidi", kinds.contains(kind) ? kind : QStringLiteral("other")}}};
                    return {};
                }
                return message.value("result").toObject();
            }
            dispatch(message);
        }
        error = gone_ ? Error{"imgur_browser_closed", putgd::strings::storage::imgur_browser::the_browser_closed_before_the(), {{"step", method}}}
                      : Error{"imgur_browser_timeout", putgd::strings::storage::imgur_browser::the_browser_didnt_answer_in(), {{"step", method}}};
        return {};
    }
};
}

// ---- Finding and starting a browser ----
namespace {
// The Flatpak browsers put.gd drives, preferred first as on PATH: Chromium-family ones over the same CDP pipe
// as a native one (flatpak run hands fds 3 and 4 through), then Firefox over loopback BiDi.
struct FlatpakApp { QString id, name; Kind kind; };
const QList<FlatpakApp>& flatpakApps() {
    static const QList<FlatpakApp> apps{
        {QStringLiteral("org.chromium.Chromium"), QStringLiteral("chromium"), Kind::Chromium},
        {QStringLiteral("com.google.Chrome"), QStringLiteral("google-chrome"), Kind::Chromium},
        {QStringLiteral("com.brave.Browser"), QStringLiteral("brave-browser"), Kind::Chromium},
        {QStringLiteral("com.microsoft.Edge"), QStringLiteral("microsoft-edge"), Kind::Chromium},
        {QStringLiteral("com.vivaldi.Vivaldi"), QStringLiteral("vivaldi"), Kind::Chromium},
        {QStringLiteral("org.mozilla.firefox"), QStringLiteral("firefox"), Kind::Firefox}};
    return apps;
}
// What `flatpak` itself says, so its own rules decide: which installation `flatpak run` uses, and the
// permissions with every override applied.
QString flatpakSays(const QString& program, const QStringList& arguments, const QProcessEnvironment& env) {
    QProcess process;
    // Untranslated: "Installation:" is a translated label.
    auto plain = env;
    plain.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    process.setProcessEnvironment(plain);
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(program, arguments);
    if (!process.waitForFinished(10000)) { process.kill(); process.waitForFinished(1000); return {}; }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) return {};
    return QString::fromUtf8(process.readAllStandardOutput().left(65536));
}
}
QList<Browser> flatpakBrowsers(const QString& flatpakProgram, const QProcessEnvironment& env) {
    QList<Browser> found;
    if (flatpakProgram.isEmpty()) return found;
    for (const auto& app : flatpakApps()) {
        const auto& id = app.id;
        QString installation;
        for (const auto& line : flatpakSays(flatpakProgram, {QStringLiteral("info"), id}, env).split(QLatin1Char('\n')))
            if (const auto t = line.trimmed(); t.startsWith(QLatin1String("Installation:"))) installation = t.mid(13).trimmed();
        // A named installation reads "system (<name>)".
        static const QRegularExpression named(QStringLiteral("^system \\((.+)\\)$"));
        if (const auto m = named.match(installation); m.hasMatch()) installation = m.captured(1);
        if (installation.isEmpty()) continue;
        // Without network access the sandbox reaches neither Imgur nor, for Firefox, its loopback BiDi socket.
        bool context = false, network = false;
        for (const auto& line : flatpakSays(flatpakProgram, {QStringLiteral("info"), QStringLiteral("--show-permissions"), id}, env).split(QLatin1Char('\n'))) {
            const auto t = line.trimmed();
            if (t.startsWith(QLatin1Char('['))) { context = t == QLatin1String("[Context]"); continue; }
            if (context && t.startsWith(QLatin1String("shared=")) && t.mid(7).split(QLatin1Char(';'), Qt::SkipEmptyParts).contains(QStringLiteral("network"))) network = true;
        }
        if (!network) continue;
        Browser b{app.name, flatpakProgram, {}, app.kind};
        b.flatpak = id;
        b.flatpakInstallation = installation;
        // The installation's exported launcher (<installation>/exports/bin/<id>): what choosing this browser
        // saves as its program, which choose() turns back into this Flatpak. The app lives at
        // <installation>/app/<id>/<arch>/<branch>/<commit>.
        const auto location = flatpakSays(flatpakProgram, {QStringLiteral("info"), QStringLiteral("--show-location"), id}, env).trimmed();
        if (const auto at = location.lastIndexOf("/app/" + id + "/"); location.startsWith('/') && at > 0)
            if (const auto launcher = location.left(at) + "/exports/bin/" + id; QFileInfo(launcher).isFile()) b.launcher = launcher;
        found.append(b);
    }
    return found;
}
QStringList flatpakRunArguments(const Browser& browser) {
    if (browser.flatpak.isEmpty()) return {};
    const auto& where = browser.flatpakInstallation;
    const QString pin = where == QLatin1String("user") ? QStringLiteral("--user")
                      : where == QLatin1String("system") ? QStringLiteral("--system")
                      : QStringLiteral("--installation=") + where;
    return {QStringLiteral("run"), pin, browser.flatpak};
}
QJsonObject Browser::toJson() const {
    // A Flatpak's path is its launcher, the program a person would choose for it. One without a launcher has none: the
    // flatpak program would be saved as a native browser, and choosing the entry means the first of its kind instead.
    QJsonObject o{{"name", name}, {"path", flatpak.isEmpty() ? path : launcher}, {"kind", kindName(kind)}, {"snap", snap}, {"flatpak", flatpak}, {"flatpakInstallation", flatpakInstallation}};
    if (isDefault) o["default"] = true;
    return o;
}
QJsonObject DefaultBrowser::toJson() const {
    QJsonObject o{{"desktopId", desktopId}, {"name", name}, {"usable", browser.has_value()}};
    if (browser) o["browser"] = browser->toJson();
    return o;
}
namespace {
QString configHome(const QProcessEnvironment& env) {
    const auto xdg = env.value("XDG_CONFIG_HOME");
    return xdg.startsWith('/') ? xdg : homeOf(env) + "/.config";
}
QStringList dirsOf(const QProcessEnvironment& env, const char* name, const QString& fallback) {
    QStringList dirs;
    for (const auto& dir : env.value(QString::fromLatin1(name), fallback).split(QLatin1Char(':'), Qt::SkipEmptyParts))
        if (dir.startsWith('/')) dirs.append(dir);
    return dirs;
}
// The [group] entries of an XDG keyfile (mimeapps.list, a .desktop file); first value of a key wins.
QHash<QString, QString> keyfileGroup(const QString& path, const QString& group) {
    QHash<QString, QString> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text) || f.size() > 262144) return out;
    bool inside = false;
    for (const auto& raw : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'))) {
        const auto line = raw.trimmed();
        if (line.startsWith(QLatin1Char('['))) { inside = line == "[" + group + "]"; continue; }
        const auto eq = line.indexOf(QLatin1Char('='));
        if (!inside || eq <= 0 || line.startsWith(QLatin1Char('#'))) continue;
        const auto key = line.left(eq).trimmed();
        if (!out.contains(key)) out.insert(key, line.mid(eq + 1).trimmed());
    }
    return out;
}
// The file a desktop ID names under one applications/ folder: each "-" may stand for a subfolder, and a
// subfolder's own name may contain "-" too (applications/vendor-name/browser.desktop is
// vendor-name-browser.desktop), so every split is tried.
QString desktopFileUnder(const QString& folder, const QString& rest, int depth = 0) {
    if (const auto path = folder + "/" + rest; QFileInfo(path).isFile()) return path;
    if (depth > 8) return {};
    for (int dash = rest.indexOf(QLatin1Char('-')); dash > 0; dash = rest.indexOf(QLatin1Char('-'), dash + 1))
        if (const auto sub = folder + "/" + rest.left(dash); QFileInfo(sub).isDir())
            if (auto found = desktopFileUnder(sub, rest.mid(dash + 1), depth + 1); !found.isEmpty()) return found;
    return {};
}
QString desktopFile(const QString& desktopId, const QProcessEnvironment& env) {
    // The first data root that has the ID wins.
    QStringList roots{dataHome(env)};
    roots += dirsOf(env, "XDG_DATA_DIRS", QStringLiteral("/usr/local/share:/usr/share"));
    for (const auto& root : roots)
        if (auto found = desktopFileUnder(root + "/applications", desktopId); !found.isEmpty()) return found;
    return {};
}
// The program a .desktop Exec line starts, past `env`, its options and VAR=value words.
QString execProgram(const QString& exec) {
    const auto words = QProcess::splitCommand(exec);
    int i = 0;
    if (i < words.size() && QFileInfo(words.at(i)).fileName() == QLatin1String("env")) {
        ++i;
        // env's own options: -u NAME and -C DIR take a word; "--" ends them.
        while (i < words.size() && words.at(i).startsWith(QLatin1Char('-'))) {
            const auto option = words.at(i++);
            if (option == QLatin1String("--")) break;
            if (option == QLatin1String("-u") || option == QLatin1String("-C") || option == QLatin1String("--unset") || option == QLatin1String("--chdir")) ++i;
        }
    }
    static const QRegularExpression assignment(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*="));
    while (i < words.size() && assignment.match(words.at(i)).hasMatch()) ++i;
    return i < words.size() ? words.at(i) : QString();
}
}
std::optional<DefaultBrowser> defaultBrowser(const QProcessEnvironment& env) {
    // mimeapps.list in the XDG order: the desktop's own list before the shared one, config before data.
    QStringList lists;
    QStringList desktops;
    for (const auto& d : env.value("XDG_CURRENT_DESKTOP").split(QLatin1Char(':'), Qt::SkipEmptyParts)) desktops.append(d.toLower());
    QStringList configDirs{configHome(env)};
    configDirs += dirsOf(env, "XDG_CONFIG_DIRS", QStringLiteral("/etc/xdg"));
    for (const auto& dir : configDirs) {
        for (const auto& d : desktops) lists.append(dir + "/" + d + "-mimeapps.list");
        lists.append(dir + "/mimeapps.list");
    }
    QStringList dataDirs{dataHome(env)};
    dataDirs += dirsOf(env, "XDG_DATA_DIRS", QStringLiteral("/usr/local/share:/usr/share"));
    for (const auto& dir : dataDirs) {
        for (const auto& d : desktops) lists.append(dir + "/applications/" + d + "-mimeapps.list");
        lists.append(dir + "/applications/mimeapps.list");
    }
    // One desktop ID: nothing when it isn't a valid installed application (the lookup goes on), else what it is.
    const auto resolve = [&](const QString& id) -> std::optional<DefaultBrowser> {
        const auto file = desktopFile(id, env);
        if (file.isEmpty()) return std::nullopt;  // not installed: the spec goes on to the next one
        const auto entry = keyfileGroup(file, QStringLiteral("Desktop Entry"));
        // Only a valid, installed application counts; otherwise the next one listed is the default.
        if (entry.value(QStringLiteral("Type")) != QLatin1String("Application") || entry.value(QStringLiteral("Hidden")) == QLatin1String("true")) return std::nullopt;
        if (const auto tryExec = entry.value(QStringLiteral("TryExec")); !tryExec.isEmpty()) {
            const auto found = tryExec.startsWith('/') ? tryExec : host::findProgram(tryExec, env);
            if (found.isEmpty() || !QFileInfo(found).isExecutable()) return std::nullopt;
        }
        {
            const auto program = execProgram(entry.value(QStringLiteral("Exec")));
            const auto resolved = program.startsWith('/') ? program : host::findProgram(program, env);
            if (program.isEmpty() || resolved.isEmpty() || !QFileInfo(resolved).isExecutable()) return std::nullopt;
        }
        DefaultBrowser found{id, entry.value(QStringLiteral("Name")), std::nullopt};
        // A Flatpak put.gd drives, with network access, as flatpak itself reports it; any other isn't driven.
        if (const auto app = entry.value(QStringLiteral("X-Flatpak")); !app.isEmpty()) {
            for (auto b : flatpakBrowsers(host::findProgram(QStringLiteral("flatpak"), env), env))
                if (b.flatpak == app) { b.isDefault = true; found.browser = b; }
            return found;
        }
        auto program = execProgram(entry.value(QStringLiteral("Exec")));
        if (!program.isEmpty() && !program.startsWith('/')) program = host::findProgram(program, env);
        if (program.isEmpty() || !QFileInfo(program).isExecutable()) return found;
        if (const auto snap = snapBehindWrapper(program); !snap.isEmpty()) program = snap;
        if (QFileInfo(program).canonicalFilePath().contains(QLatin1String("/flatpak/"))) return found;
        const auto kind = kindOf(program);
        if (kind == Kind::None) return found;
        Browser b{QFileInfo(program).fileName(), program, snapName(program), kind};
        b.isDefault = true;
        found.browser = b;
        return found;
    };
    // Default Applications only, https first: the default the person (or their desktop) set. With none valid,
    // there is no default and Automatic uses the usual order.
    for (const auto* scheme : {"x-scheme-handler/https", "x-scheme-handler/http"})
        for (const auto& list : std::as_const(lists))
            for (const auto& id : keyfileGroup(list, QStringLiteral("Default Applications")).value(QString::fromLatin1(scheme)).split(QLatin1Char(';'), Qt::SkipEmptyParts))
                if (auto found = resolve(id.trimmed())) return found;
    return std::nullopt;
}
QList<Browser> detect(const QProcessEnvironment& env) {
    QList<Browser> found;
    QStringList seen;
    // The desktop's default browser first, when put.gd can drive it.
    const auto keyOf = [](const Browser& b) {
        if (!b.snap.isEmpty()) return QStringLiteral("snap:") + b.snap;
        if (!b.flatpak.isEmpty()) return QStringLiteral("flatpak:") + b.flatpak;
        const auto resolved = QFileInfo(b.path).canonicalFilePath();
        return resolved.isEmpty() ? b.path : resolved;
    };
    if (const auto d = defaultBrowser(env); d && d->browser) { seen.append(keyOf(*d->browser)); found.append(*d->browser); }
    for (const auto& candidate : browserNames()) {
        auto path = host::findProgram(candidate.name, env);
        if (path.isEmpty()) continue;
        // A wrapper script that runs a Snap: the Snap is started directly, with its own folders.
        if (const auto snap = snapBehindWrapper(path); !snap.isEmpty()) path = snap;
        const auto resolved = QFileInfo(path).canonicalFilePath();
        // A Flatpak export: Flatpaks are found below, through flatpak itself.
        if (resolved.contains("/flatpak/")) continue;
        // Every Snap launcher resolves to /usr/bin/snap: a Snap is told apart by its own name.
        const auto snap = snapName(path);
        const auto key = snap.isEmpty() ? (resolved.isEmpty() ? path : resolved) : QStringLiteral("snap:") + snap;
        if (seen.contains(key)) continue;
        seen.append(key);
        found.append({candidate.name, path, snapName(path), candidate.kind});
    }
    for (const auto& b : flatpakBrowsers(host::findProgram(QStringLiteral("flatpak"), env), env))
        if (!seen.contains("flatpak:" + b.flatpak)) { seen.append("flatpak:" + b.flatpak); found.append(b); }
    return found;
}
Browser choose(const QJsonObject& settings, const QProcessEnvironment& env, Error& error) {
    const auto explicitPath = settings.value("browserPath").toString();
    const auto wanted = settings.value("browser").toString("auto");
    if (!explicitPath.isEmpty()) {
        const auto wrapped = snapBehindWrapper(explicitPath);
        const QString chosen = wrapped.isEmpty() ? explicitPath : wrapped;
        const QFileInfo info(chosen);
        if (!info.isFile() || !info.isExecutable()) { error = {"imgur_browser_missing", "The browser set for Imgur uploads isn't there any more. Choose another in Destinations → Imgur.", {}}; return {}; }
        // A Flatpak's exported launcher (<installation>/exports/bin/<id>): one put.gd drives, with network
        // access, started the way detect() starts it, so flatpak itself says which installation runs.
        if (info.absolutePath().endsWith(QLatin1String("/exports/bin"))) {
            for (const auto& b : flatpakBrowsers(host::findProgram(QStringLiteral("flatpak"), env), env))
                if (b.flatpak == info.fileName()) return b;
            error = {"imgur_browser_missing", "put.gd can use Chromium, Chrome, Brave, Edge, Vivaldi or Firefox installed with Flatpak, with network access, but not this Flatpak browser. Choose another in Destinations → Imgur.", {}};
            return {};
        }
        Browser b{info.fileName(), chosen, snapName(chosen), kindOf(chosen)};
        if (b.kind == Kind::None && wanted != "auto") b.kind = wanted == "firefox" ? Kind::Firefox : Kind::Chromium;
        if (b.kind == Kind::None) { error = {"imgur_browser_missing", putgd::strings::storage::imgur_browser::put_gd_cant_tell_which(), {}}; return {}; }
        return b;
    }
    for (const auto& b : detect(env))
        if (wanted == "auto" || kindName(b.kind) == wanted) return b;
    error = {"imgur_browser_missing", wanted == "auto"
        ? QStringLiteral("Imgur uploads need Chromium, Chrome, Brave, Edge, Vivaldi or Firefox installed from your distribution or as a Snap, or with Flatpak. Install one, or choose another destination.")
        : QStringLiteral("The browser chosen for Imgur uploads isn't installed. Choose another in Destinations → Imgur."), {}};
    return {};
}
QString sandboxFolder(const Browser& browser, const QProcessEnvironment& env) {
    if (!browser.snap.isEmpty()) return homeOf(env) + "/snap/" + browser.snap + "/common/putgd";
    if (!browser.flatpak.isEmpty()) return homeOf(env) + "/.var/app/" + browser.flatpak + "/putgd";
    return {};
}
QString signInProfile(const Browser& browser, const QString& profileId, const QProcessEnvironment& env) {
    static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$"));
    if (!safe.match(profileId).hasMatch()) return {};
    if (browser.sandboxed()) return sandboxFolder(browser, env) + "/imgur/" + profileId;
    return dataHome(env) + "/putgd/imgur/" + profileId + "/" + kindName(browser.kind);
}
namespace {
// A sign-in folder put.gd made: <root>/putgd/imgur/<profileId>, each of the three a real folder. A link
// there could point at files that aren't put.gd's, so such a folder is never deleted: it is listed in
// `linked` instead, so sign-out can say the sign-in stayed.
void collectSignInFolder(const QString& root, const QString& profileId, QStringList& found, QStringList* linked) {
    QString path = root;
    for (const auto& part : {QStringLiteral("putgd"), QStringLiteral("imgur"), profileId}) {
        path += "/" + part;
        const QFileInfo info(path);
        if (info.isSymLink()) { if (linked && QFileInfo(info.canonicalFilePath()).isDir()) linked->append(path); return; }
        if (!info.isDir()) return;
    }
    found.append(path);
}
}
QStringList signInProfiles(const QString& profileId, const QProcessEnvironment& env, QStringList* linked) {
    QStringList found;
    if (signInProfile(Browser{}, profileId, env).isEmpty()) return found;  // not a safe id
    collectSignInFolder(dataHome(env), profileId, found, linked);
    const QDir snaps(homeOf(env) + "/snap");
    for (const auto& snap : snaps.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        collectSignInFolder(snaps.filePath(snap) + "/common", profileId, found, linked);
    for (const auto& app : flatpakApps()) collectSignInFolder(homeOf(env) + "/.var/app/" + app.id, profileId, found, linked);
    return found;
}
QString runFolder(const Browser& browser, const QProcessEnvironment& env) {
    // The shared temp folder is never changed; only a sandboxed browser's putgd folder is put.gd's own to make private.
    const auto base = browser.sandboxed() ? sandboxFolder(browser, env) : QDir::tempPath();
    // A putgd folder that is a link could put the profile and the image somewhere else entirely.
    if (browser.sandboxed() && (QFileInfo(base).isSymLink() || !privateFolder(base))) return {};
    QTemporaryDir dir(base + "/imgur-run-XXXXXX");
    if (!dir.isValid()) return {};
    dir.setAutoRemove(false);
    QFile::setPermissions(dir.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return dir.path();
}

struct Launch {
    static std::unique_ptr<Session> run(const Session::Options& options, Error& error) {
        const bool chromium = options.browser.kind == Kind::Chromium;
        QStringList arguments;
        if (chromium) {
            arguments << "--remote-debugging-pipe" << "--user-data-dir=" + options.profile << "--no-first-run" << "--no-default-browser-check"
                      << "--disable-extensions" << "--disable-sync" << "--disable-background-networking" << "--disable-component-update"
                      << "--mute-audio" << "--password-store=basic";
            if (!options.visible) arguments << "--headless=new";
            arguments << "about:blank";
        } else {
            arguments << "--no-remote" << "--new-instance" << "--profile" << options.profile << "--remote-debugging-port=0";
            if (!options.visible) arguments << "--headless";
            arguments << "about:blank";
            // Quiet first runs: no default-browser check, welcome page or data-reporting notice.
            QFile prefs(options.profile + "/user.js");
            if (prefs.open(QIODevice::WriteOnly | QIODevice::Truncate))
                prefs.write("user_pref(\"browser.shell.checkDefaultBrowser\", false);\nuser_pref(\"browser.aboutwelcome.enabled\", false);\n"
                            "user_pref(\"datareporting.policy.dataSubmissionEnabled\", false);\nuser_pref(\"toolkit.telemetry.reportingpolicy.firstRun\", false);\n"
                            "user_pref(\"browser.startup.homepage_override.mstone\", \"ignore\");\n");
        }
        int toChild[2] = {-1, -1}, fromChild[2] = {-1, -1}, errors[2] = {-1, -1};
        const auto cleanup = [&] { for (int fd : {toChild[0], toChild[1], fromChild[0], fromChild[1], errors[0], errors[1]}) if (fd >= 0) ::close(fd); };
        if ((chromium && (::pipe2(toChild, O_CLOEXEC) != 0 || ::pipe2(fromChild, O_CLOEXEC) != 0)) || (!chromium && ::pipe2(errors, O_CLOEXEC) != 0)) {
            cleanup();
            error = {"imgur_browser_failed", putgd::strings::storage::imgur_browser::couldnt_prepare_the_browsers_automation(), {}};
            return {};
        }
        // Everything the child needs is made before fork: after it, only async-signal-safe calls.
        QList<QByteArray> words{QFile::encodeName(options.browser.path)}, variables;
        // A Flatpak runs as `flatpak run --user|--system <id> …`.
        for (const auto& word : flatpakRunArguments(options.browser)) words.append(QFile::encodeName(word));
        for (const auto& argument : arguments) words.append(QFile::encodeName(argument));
        for (const auto& variable : options.environment.toStringList()) variables.append(variable.toLocal8Bit());
        std::vector<char*> argv, envp;
        for (auto& word : words) argv.push_back(word.data());
        for (auto& variable : variables) envp.push_back(variable.data());
        argv.push_back(nullptr);
        envp.push_back(nullptr);
        // The guardian: a child made before the browser, leader of its own process group, which the browser joins.
        // It only waits for this worker to end, however it ends (a SIGKILL included), and then ends the group:
        // PR_SET_PDEATHSIG reaches only the browser's first process, not its renderers. A byte on its pipe is the
        // worker saying it has ended the group itself. A group's number can't be handed out again while any process
        // is in it, and the guardian is in it from before the browser starts until its last signal, so every signal
        // sent to the group reaches only the browser's processes and the guardian. It reads one pipe; nothing else
        // after fork.
        int watch[2] = {-1, -1};
        const pid_t guardian = ::pipe2(watch, O_CLOEXEC) == 0 ? ::fork() : -1;
        if (guardian == 0) {
            ::setpgid(0, 0);
            // It holds nothing of the worker's: no pipe to the browser or the resident stays open through it.
            for (int fd = 0; fd < 4096; ++fd) if (fd != watch[0]) ::close(fd);
            struct sigaction ignore{};
            ignore.sa_handler = SIG_IGN;
            ::sigaction(SIGTERM, &ignore, nullptr);
            char byte;
            ssize_t got;
            while ((got = ::read(watch[0], &byte, 1)) < 0 && errno == EINTR) {}
            if (got == 1) ::_exit(0);
            // The worker is gone. SIGTERM first, so a browser shuts down its own way (a Flatpak Chromium's portal
            // sandboxes go with it), then after 2 s SIGKILL for whatever is left, this guardian included.
            ::kill(0, SIGTERM);
            const timespec pause{2, 0};
            ::nanosleep(&pause, nullptr);
            ::kill(0, SIGKILL);
            ::_exit(0);
        }
        if (watch[0] >= 0) ::close(watch[0]);
        // Without a guardian the browser's other processes could outlive a worker that is killed: it doesn't run.
        if (guardian < 0) {
            if (watch[1] >= 0) ::close(watch[1]);
            cleanup();
            error = {"imgur_browser_failed", "Couldn't start the browser safely.", {}};
            return {};
        }
        ::setpgid(guardian, guardian);
        const auto dismiss = [&] {
            const char done = 1;
            while (::write(watch[1], &done, 1) < 0 && errno == EINTR) {}
            ::close(watch[1]);
            int status = 0;
            while (::waitpid(guardian, &status, 0) < 0 && errno == EINTR) {}
        };
        const int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
        const pid_t parent = ::getpid();
        // A Flatpak Chromium's first process is bwrap, and a SIGKILL there kills the browser inside without
        // its shutdown, which leaves the sandbox its zygote got from the Flatpak portal running for good.
        // It gets no death signal: when this worker ends its pipe closes and the browser closes itself
        // (0.1 s on aurora), and the guardian ends the rest.
        const bool deathSignal = !(chromium && !options.browser.flatpak.isEmpty());
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::setpgid(0, guardian);
            if (deathSignal) ::prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (::getppid() != parent) ::_exit(127);
            sigset_t none; sigemptyset(&none); ::sigprocmask(SIG_SETMASK, &none, nullptr);
            ::signal(SIGPIPE, SIG_DFL);
            if (devnull >= 0) { ::dup2(devnull, STDIN_FILENO); ::dup2(devnull, STDOUT_FILENO); }
            if (chromium) {
                if (devnull >= 0) ::dup2(devnull, STDERR_FILENO);
                // fd 3 is what the browser reads, fd 4 what it writes.
                const int in = ::fcntl(toChild[0], F_DUPFD, 10), out = ::fcntl(fromChild[1], F_DUPFD, 10);
                ::dup2(in, 3);
                ::dup2(out, 4);
            } else {
                ::dup2(errors[1], STDERR_FILENO);
            }
            ::execve(argv[0], argv.data(), envp.data());
            ::_exit(127);
        }
        if (devnull >= 0) ::close(devnull);
        if (pid > 0) ::setpgid(pid, guardian);
        // The browser runs only inside the guardian's group (the guardian gone, it isn't).
        if (pid < 0 || ::getpgid(pid) != guardian) {
            if (pid > 0) { ::kill(pid, SIGKILL); int status = 0; while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {} }
            dismiss();
            cleanup();
            error = {"imgur_browser_failed", "Couldn't start the browser.", {}};
            return {};
        }
        std::unique_ptr<Session> session;
        bool ok = false;
        if (chromium) {
            auto cdp = std::make_unique<CdpSession>();
            ::close(toChild[0]); ::close(fromChild[1]);
            cdp->toBrowser = toChild[1]; cdp->fromBrowser = fromChild[0];
            ::fcntl(cdp->fromBrowser, F_SETFL, ::fcntl(cdp->fromBrowser, F_GETFL) | O_NONBLOCK);
            ::fcntl(cdp->toBrowser, F_SETFL, ::fcntl(cdp->toBrowser, F_GETFL) | O_NONBLOCK);
            cdp->options_ = options; cdp->pid_ = pid; cdp->group_ = guardian; cdp->guardian_ = watch[1]; cdp->guardianPid_ = guardian;
            ok = cdp->begin(error);
            session = std::move(cdp);
        } else {
            auto bidi = std::make_unique<BidiSession>();
            ::close(errors[1]);
            bidi->errorPipe = errors[0];
            bidi->options_ = options; bidi->pid_ = pid; bidi->group_ = guardian; bidi->guardian_ = watch[1]; bidi->guardianPid_ = guardian;
            ok = bidi->begin(error);
            session = std::move(bidi);
        }
        if (!ok) {
            // A Chromium whose profile is in use waits silently; say so rather than "timed out".
            if (chromium && error.code == "imgur_browser_timeout")
                error = {"imgur_browser_profile_busy", putgd::strings::storage::imgur_browser::the_browser_didnt_answer_another(), {}};
            session->close();
            return {};
        }
        return session;
    }
};
std::unique_ptr<Session> Session::start(const Options& options, Error& error) {
    if (options.browser.kind == Kind::None) { error = {"imgur_browser_missing", putgd::strings::storage::imgur_browser::no_browser_was_chosen_imgur(), {}}; return {}; }
    return Launch::run(options, error);
}
// Each driver closes in its own destructor, while it can still ask the browser to close; this only
// makes sure the process group is gone.
Session::~Session() { reap(0); }
void Session::close() {
    if (pid_ <= 0) return;
    requestClose();
    reap(1500);
}
void Session::reap(int graceMs) {
    if (pid_ > 0) {
        // Wait for the browser's first process to exit without reaping it. The group is the guardian's, which stays in
        // it (killed, then a zombie until it is reaped below), so its number can't be reused before the group kill.
        const auto exited = [this](int ms) {
            QElapsedTimer timer; timer.start();
            siginfo_t info{};
            do {
                info.si_pid = 0;
                if (::waitid(P_PID, id_t(pid_), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == pid_) return true;
                ::usleep(20000);
            } while (timer.elapsed() < ms);
            return false;
        };
        // A browser that didn't close when asked gets SIGTERM, so it still shuts down its own way, before
        // the SIGKILL below.
        if (graceMs > 0 && !exited(graceMs)) { ::kill(-group_, SIGTERM); exited(2000); }
        // The whole group: renderers, GPU and content processes, crash handlers, and the guardian.
        ::kill(-group_, SIGKILL);
    }
    // The guardian went with the group's SIGKILL; the byte only matters to one that is somehow still there.
    if (guardian_ >= 0) { const char done = 1; while (::write(guardian_, &done, 1) < 0 && errno == EINTR) {} ::close(guardian_); guardian_ = -1; }
    if (guardianPid_ > 0) { int status = 0; while (::waitpid(guardianPid_, &status, 0) < 0 && errno == EINTR) {} guardianPid_ = -1; }
    if (pid_ > 0) {
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
        pid_ = -1;
    }
    gone_ = true;
}
bool Session::allowed(const QUrl& url) const {
    const auto scheme = url.scheme();
    if (scheme == QLatin1String("data") || scheme == QLatin1String("blob") || scheme == QLatin1String("about")) return true;
    if (scheme == QLatin1String("https") && url.port(-1) == -1 && allowedHost(url.host(), options_.visible)) return true;
    // A fixture's own origin only, never any other loopback service.
    const auto& fixture = options_.fixtureOrigin;
    return fixture.isValid() && !fixture.isEmpty() && scheme == fixture.scheme() && url.host() == fixture.host() && url.port() == fixture.port();
}
}
