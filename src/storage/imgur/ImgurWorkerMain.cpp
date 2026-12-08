// putgd-imgur-worker: one Imgur request per process.
//
// The resident writes one request line on stdin: {schemaVersion:1, method, destination, ...}.
// Later stdin lines are {"ack":...} for a checkpoint and {"cancel":true}; a closed stdin cancels.
// The worker writes newline JSON on stdout: {"event":"progress",...}, {"event":"checkpoint",...}
// and one final {"ok":true,"result":{...}} or {"ok":false,"error":{...},"uncertain":bool}.
//
// Imgur has no API key anyone can get, so the worker uploads the way a person does: it starts the
// user's browser for this request (ImgurBrowser.h), opens imgur.com's upload page and puts the file
// into its file input. The page then makes its own calls (an album, the upload, the album's cover),
// and a hook reports Imgur's answers back. Deletion runs Imgur's own delete calls from inside its
// page. Nothing is sent outside Imgur's hosts, and the delete keys are never logged.
#include "ImgurBrowser.h"
#include "ImgurCommon.h"
#include "core/BuildInfo.h"
#include "core/CaBundle.h"
#include "core/HostEnvironment.h"
#include "core/StorageProvider.h"
#include "storage/worker/WorkerStdio.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QtEndian>
#include <cmath>
#include <csignal>

namespace putgd::imgur {
namespace {
constexpr qint64 maximumLine = 64 * 1024;
worker::Stdio stdio{maximumLine, "imgur"};
auto& cancelled = stdio.cancelled;
Error stoppedError() { return {"cancelled", "Upload cancelled", {}}; }

QString literal(const QString& text) { return QString::fromUtf8(QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact)).mid(1).chopped(1); }

// What the page shows: whether the file input is there, and the words of a dialog or toast that
// explains a refusal (anonymous size limit, unsupported type, region block, challenge).
const char* pageState = R"JS(JSON.stringify({
  ready: !!document.querySelector('#file-input'),
  state: document.readyState,
  authed: /(?:^|;\s*)is_authed=1/.test(document.cookie),
  large: !!document.querySelector('.UploadLargeDialog'),
  captcha: !!document.querySelector('iframe[src*="recaptcha"]'),
  origin: location.origin,
  text: ((document.body && document.body.innerText) || '').slice(0, 600)
}))JS";

struct Page {
    bool ready = false, authed = false, large = false, captcha = false;
    QString text, origin;
};
Page readPage(Session& session, Error& error) {
    const auto raw = session.evaluate(QString::fromUtf8(pageState), 10000, error);
    const auto o = QJsonDocument::fromJson(raw.toUtf8()).object();
    return {o.value("ready").toBool(), o.value("authed").toBool(), o.value("large").toBool(), o.value("captcha").toBool(), o.value("text").toString(), o.value("origin").toString()};
}
Error regionError() {
    return {"imgur_unavailable_region", "Imgur isn't available in your region, so put.gd can't upload there. Choose another destination.", {}};
}
Error challengeClosed() {
    return {"imgur_challenge", "Imgur wanted to check that a person is uploading, and its window closed before that was done. Upload again to open it once more.", {}};
}
// A short note at the top of put.gd's own browser window while a person finishes a check there.
QString banner(const QString& text) {
    return QString(R"JS((() => {
  const id = 'putgd-handoff';
  let b = document.getElementById(id);
  if (!b) { b = document.createElement('div'); b.id = id; document.documentElement.appendChild(b); }
  b.textContent = %1;
  b.setAttribute('style', 'position:fixed;z-index:2147483647;left:0;right:0;top:0;padding:10px 16px;font:15px sans-serif;background:#1f1f1f;color:#f4c430;border-bottom:2px solid #f4c430');
  return JSON.stringify(true);
})())JS").arg(literal(text));
}
const QString challengeNote = QStringLiteral("put.gd: Imgur wants to check that a person is uploading. Complete the check here. put.gd then finishes the upload and closes this window.");
const QString signInNote = QStringLiteral("put.gd: sign in to Imgur here for this destination. put.gd then finishes the upload and closes this window.");

class Worker {
public:
    explicit Worker(QJsonObject request) : request_(std::move(request)), destination_(Destination::fromJson(request_.value("destination").toObject())) {
        env_ = host::environment();
    }
    QJsonObject run(Error& error, bool& uncertain) {
        const auto method = request_.value("method").toString();
        if (method == "detectBrowsers") return detectBrowsers();
        if (auto e = validateSettings(destination_.settings)) { error = e; return {}; }
        if (method == "upload") return upload(error, uncertain);
        if (method == "remove") return remove(error, uncertain);
        if (method == "stat") return stat(error);
        if (method == "testDestination") return testDestination(error);
        if (method == "testUpload") return testUpload(error, uncertain);
        if (method == "signIn") return signIn(error);
        if (method == "signOut") return signOut(error);
        error = {"imgur_protocol", "Unknown Imgur request.", {}};
        return {};
    }

private:
    QJsonObject request_;
    Destination destination_;
    QProcessEnvironment env_;
    Browser browser_;
    QString run_, profile_, client_;

    QString upload_page() const { return destination_.settings.value("uploadUrl").toString(uploadUrl); }
    QJsonObject detectBrowsers() {
        QJsonArray list;
        for (const auto& b : detect(env_)) list.append(b.toJson());
        QJsonObject out{{"browsers", list}};
        // What the desktop's default browser is, and whether put.gd can drive it: Check browser says why it picked one.
        if (const auto d = defaultBrowser(env_)) out["defaultBrowser"] = d->toJson();
        return out;
    }
    // The browser, its profile (the destination's signed-in one, or a throwaway one), and a session
    // on Imgur's upload page with the page ready.
    std::unique_ptr<Session> open(bool visible, bool allowList, bool persistent, Error& error) {
        // Automatic tries each browser it found, the desktop's default first, until one starts and answers
        // its automation channel: a default that can't be driven after all falls back to the next.
        QList<Browser> candidates;
        if (destination_.settings.value("browser").toString("auto") == QLatin1String("auto") && destination_.settings.value("browserPath").toString().isEmpty())
            candidates = detect(env_);
        if (candidates.size() < 2) { candidates = {choose(destination_.settings, env_, error)}; if (error) return {}; }
        for (int i = 0; i < candidates.size(); ++i) {
            error = {};
            auto session = openWith(candidates.at(i), visible, allowList, persistent, error);
            if (session || cancelled.load()) return session;
            // A browser that never answered: with a throwaway profile "busy" can only mean the browser itself.
            QStringList startup{"imgur_browser_failed", "imgur_browser_timeout", "imgur_browser_closed"};
            if (!persistent) startup.append(QStringLiteral("imgur_browser_profile_busy"));
            if (!startup.contains(error.code) || i + 1 == candidates.size()) return {};
            std::unique_ptr<Session> none;
            finish(none);
        }
        return {};
    }
    std::unique_ptr<Session> openWith(const Browser& browser, bool visible, bool allowList, bool persistent, Error& error) {
        browser_ = browser;
        run_ = runFolder(browser_, env_);
        if (run_.isEmpty()) { error = {"imgur_browser_profile_denied", "put.gd couldn't make a private folder for the browser.", {}}; return {}; }
        if (persistent) {
            profile_ = signInProfile(browser_, destination_.profileId, env_);
            if (profile_.isEmpty() || !QDir().mkpath(profile_) || !QFile::setPermissions(profile_, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)) {
                error = {"imgur_browser_profile_denied", "put.gd couldn't make the browser profile for this Imgur destination.", {}};
                return {};
            }
        } else {
            profile_ = run_ + "/profile";
            QDir().mkpath(profile_);
        }
        return start(visible, allowList, error);
    }
    void finish(std::unique_ptr<Session>& session) {
        if (session) session->close();
        session.reset();
        // The throwaway profile and any staged copy of the file go with the run.
        if (!run_.isEmpty()) QDir(run_).removeRecursively();
        run_.clear();
    }
    // Until the upload page offers its file input, or (headless) shows a check, which goes to the visible window.
    // A visible window waits for the person as long as an upload may take.
    bool waitReady(Session& session, Page& page, Error& error, bool visible = false) {
        QElapsedTimer timer; timer.start();
        qint64 lastBeat = 0;
        while (timer.elapsed() < (visible ? 15 * 60 * 1000 : 30000)) {
            if (visible && timer.elapsed() - lastBeat > 30000) { lastBeat = timer.elapsed(); stdio.progress("uploading", 0, 0); }
            if (!session.pump(250)) { error = cancelled.load() ? stoppedError() : Error{"imgur_browser_closed", "The browser closed before Imgur's page loaded.", {}}; return false; }
            Error e;
            page = readPage(session, e);
            if (e) continue;
            if (page.ready || (page.captcha && !visible)) return true;
            if (page.text.contains("not available in your region", Qt::CaseInsensitive) || page.text.contains("not viewable in your region", Qt::CaseInsensitive)) { error = regionError(); return false; }
        }
        error = {"imgur_layout_changed", "Imgur's upload page didn't offer its file input. Imgur may have changed it; put.gd needs an update before it can upload there.", {}};
        return false;
    }
    // The path the browser reads the file from: a Snap or Flatpak browser sees neither /tmp nor the
    // rest of home, so it gets a copy in its own folder.
    QString stage(const QString& path, const QString& name, Error& error) {
        // Always an absolute path: a browser resolves a relative one against its own working folder.
        if (!browser_.sandboxed()) return QFileInfo(path).absoluteFilePath();
        const auto staged = run_ + "/" + (name.isEmpty() ? QFileInfo(path).fileName() : QFileInfo(name).fileName());
        if (!QFile::copy(path, staged)) { error = {"imgur_browser_profile_denied", "put.gd couldn't hand the file to the browser's sandbox.", {}}; return {}; }
        return staged;
    }

    // A page-hook report put.gd trusts: one of Imgur's API calls (or the configured fixture's), by exact endpoint.
    bool trusted(const QJsonObject& r) const {
        const QUrl url(r.value("u").toString());
        const QUrl page(upload_page());
        if (url.scheme() == "https" && url.host() == QLatin1String("api.imgur.com") && url.port(-1) == -1) return true;
        return isLoopbackUrl(page.toString()) && url.scheme() == page.scheme() && url.host() == page.host() && url.port() == page.port();
    }
    struct Answer { int status = -1; QJsonObject body; QString auth, url; bool seen = false; };
    // The last trusted report of `method` on exactly `path` (or under it, for a PUT to an album).
    Answer answer(const QList<QJsonObject>& reports, const QString& method, const QString& path, bool prefix = false) const {
        Answer a;
        for (const auto& r : reports) {
            if (!trusted(r) || r.value("p").toString() == QLatin1String("start") || r.value("m").toString().compare(method, Qt::CaseInsensitive) != 0) continue;
            const auto at = QUrl(r.value("u").toString()).path();
            if (prefix ? !at.startsWith(path) : at != path) continue;
            a.seen = true;
            a.status = r.value("s").toInt();
            a.body = QJsonDocument::fromJson(r.value("b").toString().toUtf8()).object();
            a.auth = r.value("a").toString();
            a.url = r.value("u").toString();
        }
        return a;
    }
    // Whether the page started this call at all, answered or not: an upload that started may have reached Imgur.
    bool started(const QList<QJsonObject>& reports, const QString& method, const QString& path) const {
        for (const auto& r : reports)
            if (trusted(r) && r.value("p").toString() == QLatin1String("start") && r.value("m").toString().compare(method, Qt::CaseInsensitive) == 0 && QUrl(r.value("u").toString()).path() == path) return true;
        return false;
    }
    // The client ID Imgur's own page used: its Authorization header, else the client_id in the call's address.
    static QString clientIdOf(const Answer& a) {
        if (a.auth.startsWith(QLatin1String("Client-ID "), Qt::CaseInsensitive)) return a.auth.mid(10).trimmed().left(64);
        return QUrlQuery(QUrl(a.url)).queryItemValue(QStringLiteral("client_id")).left(64);
    }
    // put.gd's own words only: Imgur's reply text never reaches a message.
    static Error refused(const Answer& a, const QString& step) {
        if (a.status == 429) return {"imgur_rate_limited", "Imgur is limiting uploads from your network right now. Wait a while, then try again.", {{"httpStatus", a.status}, {"requestStage", step}}};
        return {"imgur_upload_refused", QString("Imgur refused the upload (HTTP %1).").arg(a.status), {{"httpStatus", a.status}, {"requestStage", step}}};
    }
    static bool overLimit(const Answer& captcha) {
        const auto data = captcha.body.value("data").toObject();
        return captcha.seen && (data.value("OverLimit").toInt() == 1 || data.value("overLimits").toInt() == 1);
    }
    // The page the file goes into must still be Imgur's (or the configured fixture's).
    bool onUploadPage(Session& session, Error& error) {
        Error e;
        const auto page = readPage(session, e);
        const QUrl expected(upload_page());
        const auto origin = expected.scheme() + "://" + expected.host() + (expected.port(-1) == -1 ? QString() : ":" + QString::number(expected.port()));
        if (!e && page.ready && page.origin == origin) return true;
        error = {"imgur_layout_changed", "Imgur's upload page wasn't where put.gd expected it, so the file wasn't handed to it.", {}};
        return false;
    }

    enum class Sent { Uploaded, Challenge, SignIn, Failed };
    // Puts the file into the page and waits for Imgur's answers. From the moment the file is handed over the
    // outcome is uncertain, unless the page says for sure that nothing was sent. Headless, a check Imgur
    // asks for (or a size that needs an account) comes back as Challenge or SignIn for a visible window;
    // visible, a person may finish the check, and the wait lasts until the upload or the window closes.
    Sent send(Session& session, const QString& path, qint64 bytes, bool visible, QJsonObject& out, Error& error, bool& uncertain) {
        stdio.progress("uploading", 0, bytes);
        // A check Imgur already shows goes to the visible window before any file is handed over.
        if (!visible) { Error e; if (readPage(session, e).captcha && !e) { uncertain = false; return Sent::Challenge; } }
        if (!onUploadPage(session, error)) return Sent::Failed;
        // Lab only: Imgur's check can't be asked for on demand, so acceptance runs force the headless attempt to
        // take the visible window's path before anything is handed over. Production never sets this.
        if (!visible && qEnvironmentVariableIntValue("PUTGD_IMGUR_FORCE_CHALLENGE") == 1) { uncertain = false; return Sent::Challenge; }
        session.reports.clear();
        uncertain = true;
        if (!session.setFile("#file-input", path, error)) return Sent::Failed;
        const qint64 budget = visible ? 15 * 60 * 1000 : destination_.settings.value("requestTimeoutMs").toInt(180000);
        QElapsedTimer timer; timer.start();
        qint64 lastCheck = 0, lastBeat = 0;
        for (;;) {
            if (!session.pump(250)) {
                if (cancelled.load()) { error = stoppedError(); error.message = QStringLiteral("The upload was cancelled after the file was handed to Imgur. It may already be uploaded."); return Sent::Failed; }
                const auto upload = answer(session.reports, "POST", "/3/upload");
                // Closed while Imgur's check waited: the page never sent the upload.
                if (visible && !started(session.reports, "POST", "/3/upload") && overLimit(answer(session.reports, "POST", "/3/upload/checkcaptcha"))) { uncertain = false; error = challengeClosed(); return Sent::Failed; }
                error = {"imgur_outcome_unknown", "The browser closed while Imgur was uploading, so the image may already be on Imgur. Check your links, or select Retry upload (this may upload a second copy).", {}};
                return Sent::Failed;
            }
            // A visible wait says it is still alive, so the resident doesn't take it for a stalled helper.
            if (timer.elapsed() - lastBeat > 30000) { lastBeat = timer.elapsed(); stdio.progress("uploading", 0, bytes); }
            const auto upload = answer(session.reports, "POST", "/3/upload");
            if (!upload.seen) {
                // Imgur asks for a check before the upload call: nothing was sent yet.
                // Only while the upload call never started: then nothing was sent, and the visible window may send it.
                if (!visible && !started(session.reports, "POST", "/3/upload") && overLimit(answer(session.reports, "POST", "/3/upload/checkcaptcha"))) { uncertain = false; return Sent::Challenge; }
                const auto album = answer(session.reports, "POST", "/3/album");
                if (album.seen && album.status != 200) { uncertain = false; error = refused(album, "album"); return Sent::Failed; }
            } else {
                if (upload.status != 200) {
                    // A 4xx (but a timeout) is a refusal, and nothing was stored. Anything else leaves it unknown.
                    if (upload.status >= 400 && upload.status < 500 && upload.status != 408) { uncertain = false; error = refused(upload, "upload"); return Sent::Failed; }
                    error = {"imgur_outcome_unknown", QString("Imgur didn't confirm the upload (HTTP %1), so the image may already be on Imgur. Check your links, or select Retry upload (this may upload a second copy).").arg(upload.status), {{"httpStatus", upload.status}}};
                    return Sent::Failed;
                }
                stdio.progress("finalizing", bytes, bytes);
                // Let the page attach the image to its album (the album's cover call), briefly.
                QElapsedTimer wait; wait.start();
                while (wait.elapsed() < 3000 && !answer(session.reports, "PUT", "/3/album/", true).seen && session.pump(200)) {}
                const auto album = answer(session.reports, "POST", "/3/album");
                out = {{"upload", upload.body.value("data").toObject()}, {"album", album.status == 200 ? album.body.value("data").toObject() : QJsonObject{}},
                       {"clientId", clientIdOf(upload).isEmpty() ? clientIdOf(album) : clientIdOf(upload)}};
                return Sent::Uploaded;
            }
            // What the page shows without a request: a size that needs an account, a refused type, a check.
            if (timer.elapsed() - lastCheck > 1000) {
                lastCheck = timer.elapsed();
                Error e;
                const auto page = readPage(session, e);
                if (!e && page.large) {
                    uncertain = false;
                    if (!visible && signedIn(destination_.settings)) return Sent::SignIn;
                    error = {"imgur_sign_in_required", "Imgur takes images this large only from a signed-in account. Choose Signed in for this destination in Destinations → Imgur, or upload a smaller image.", {}};
                    return Sent::Failed;
                }
                if (!e && page.text.contains("can't upload that type of file", Qt::CaseInsensitive)) { uncertain = false; error = {"destination_type_unsupported", "Imgur doesn't accept this type of file.", {}}; return Sent::Failed; }
                if (!e && page.captcha && !visible && !started(session.reports, "POST", "/3/upload")) { uncertain = false; return Sent::Challenge; }
                if (!answer(session.reports, "POST", "/3/album").seen && timer.elapsed() > 20000 && !visible) {
                    // Nothing went out that put.gd saw, but the file was handed over: it stays unknown.
                    error = {"imgur_layout_changed", "Imgur's upload page didn't start the upload the way put.gd expects. Imgur may have changed it; put.gd needs an update before it can upload there.", {}};
                    return Sent::Failed;
                }
            }
            if (timer.elapsed() > budget) {
                error = visible ? challengeClosed() : Error{"imgur_outcome_unknown", "Imgur didn't answer the upload in time, so the image may already be on Imgur. Check your links, or select Retry upload (this may upload a second copy).", {}};
                return Sent::Failed;
            }
        }
    }
    // The receipt for what Imgur answered, or an error when its answer isn't one put.gd trusts.
    QJsonObject receipt(const QJsonObject& sent, const Artifact& artifact, Error& error) {
        const auto data = sent.value("upload").toObject();
        const auto album = sent.value("album").toObject();
        const auto link = acceptedLink(data.value("link").toString(), destination_.settings);
        const auto deletehash = data.value("deletehash").toString();
        static const QRegularExpression keyShape(QStringLiteral("^[A-Za-z0-9]{5,40}$")), idShape(QStringLiteral("^[A-Za-z0-9]{5,12}$"));
        static const QStringList types{QStringLiteral("image/png"), QStringLiteral("image/jpeg"), QStringLiteral("image/gif"), QStringLiteral("image/apng")};
        // The image the page reported is the one its link names. Without the client ID the page used, the delete keys
        // are still kept: the image can be deleted through Imgur's delete page, only its empty album can't.
        if (link.isEmpty() || !keyShape.match(deletehash).hasMatch() || data.value("id").toString() != imageId(link)) {
            error = {"imgur_layout_changed", "Imgur answered the upload, but not with a link and delete key put.gd trusts. The image may be on Imgur; check imgur.com.", {}};
            return {};
        }
        StorageReceipt receipt;
        receipt.destination = destination_;
        receipt.directUrl = link;
        receipt.publicationId = request_.value("publicationId").toString();
        receipt.concurrencyToken = request_.value("objectReference").toObject().value("nonce").toString();
        const auto type = data.value("type").toString();
        const auto size = data.value("size").toDouble(-1);
        QJsonObject reference{{"schemaVersion", 1}, {"imageId", imageId(link)}, {"deletehash", deletehash}, {"url", link},
                              {"sha256", artifact.sha256}, {"account", signedIn(destination_.settings) ? "signedIn" : "anonymous"}, {"browser", kindName(browser_.kind)}};
        if (types.contains(type)) reference["type"] = type;
        if (size >= 0 && size <= 1e10 && size == std::floor(size)) reference["bytes"] = size;
        if (keyShape.match(album.value("deletehash").toString()).hasMatch() && idShape.match(album.value("id").toString()).hasMatch()) {
            reference["albumId"] = album.value("id").toString();
            reference["albumDeletehash"] = album.value("deletehash").toString();
        }
        if (const auto client = sent.value("clientId").toString(); keyShape.match(client).hasMatch()) reference["clientId"] = client;
        receipt.objectReference = reference;
        return receipt.toJson();
    }
    // Albums an attempt that didn't finish left behind (each web upload makes one first). Remembers the client
    // ID the page used, which deleting them needs even after its window is gone.
    QStringList leftAlbums(const QList<QJsonObject>& reports) {
        QStringList keys;
        static const QRegularExpression keyShape(QStringLiteral("^[A-Za-z0-9]{5,40}$"));
        for (const auto& r : reports) {
            if (!trusted(r) || r.value("p").toString() == QLatin1String("start") || r.value("m").toString().compare("POST", Qt::CaseInsensitive) != 0 || QUrl(r.value("u").toString()).path() != "/3/album" || r.value("s").toInt() != 200) continue;
            Answer a; a.auth = r.value("a").toString(); a.url = r.value("u").toString();
            if (const auto client = clientIdOf(a); client_.isEmpty() && keyShape.match(client).hasMatch()) client_ = client;
            const auto key = QJsonDocument::fromJson(r.value("b").toString().toUtf8()).object().value("data").toObject().value("deletehash").toString();
            if (keyShape.match(key).hasMatch()) keys.append(key);
        }
        return keys;
    }
    // A person finishes what Imgur asks in put.gd's own browser window, on the same profile; the same upload
    // then goes on there, and the window closes. put.gd never solves or bypasses a check itself.
    Sent handOff(std::unique_ptr<Session>& session, Sent why, const QString& path, qint64 bytes, QJsonObject& out, Error& error, bool& uncertain, QStringList& albums) {
        albums += leftAlbums(session->reports);
        session->close();
        session.reset();
        // A person may sign in with Google or Apple: no allow-list for the sign-in window.
        auto visible = start(true, why != Sent::SignIn, error);
        if (!visible) return Sent::Failed;
        session = std::move(visible);
        Page page;
        if (why == Sent::SignIn) {
            if (!session->navigate(QStringLiteral("https://imgur.com/signin"), error)) return Sent::Failed;
            bool authed = false;
            QElapsedTimer timer; timer.start();
            qint64 lastBeat = 0;
            while (!authed && timer.elapsed() < 15 * 60 * 1000 && session->pump(1000)) {
                Error e;
                session->evaluate(banner(signInNote), 5000, e);
                const auto raw = session->evaluate(QStringLiteral("JSON.stringify(/(?:^|;\\s*)is_authed=1/.test(document.cookie))"), 5000, e);
                authed = !e && raw == "true";
                if (timer.elapsed() - lastBeat > 30000) { lastBeat = timer.elapsed(); stdio.progress("uploading", 0, bytes); }
            }
            if (!authed) {
                error = cancelled.load() ? stoppedError() : Error{"imgur_sign_in_required", "Imgur's sign-in window closed before you signed in, so the image wasn't uploaded. Upload again to sign in.", {}};
                return Sent::Failed;
            }
            // Signed in: the sign-in window, which reaches any host, closes. The upload goes on in a new headless
            // session on the same profile, with the allow-list, and a check Imgur asks for then opens a restricted
            // visible window.
            session->close();
            session.reset();
            auto restricted = start(false, true, error);
            if (!restricted) return Sent::Failed;
            session = std::move(restricted);
            if (!session->navigate(upload_page(), error) || !waitReady(*session, page, error)) return Sent::Failed;
            // The new session must still be signed in: a signed-in destination never uploads anonymously.
            if (!page.authed) { error = {"imgur_sign_in_required", "Imgur's sign-in didn't stay in put.gd's browser profile, so the image wasn't uploaded. Select Sign in in Destinations → Imgur, then upload again.", {}}; return Sent::Failed; }
            const auto outcome = send(*session, path, bytes, false, out, error, uncertain);
            if (outcome == Sent::Challenge) return handOff(session, Sent::Challenge, path, bytes, out, error, uncertain, albums);
            return outcome == Sent::SignIn ? (error = {"imgur_sign_in_required", "Imgur still asks to sign in for this image.", {}}, Sent::Failed) : outcome;
        }
        if (!session->navigate(upload_page(), error)) return Sent::Failed;
        Error ignored;
        session->evaluate(banner(why == Sent::SignIn ? signInNote : challengeNote), 5000, ignored);
        if (!waitReady(*session, page, error, true)) return Sent::Failed;
        return send(*session, path, bytes, true, out, error, uncertain);
    }
    // Deletes albums an unfinished attempt left (and any the page made besides the upload's own), from
    // inside Imgur's page; best effort.
    void dropAlbums(Session& session, QStringList albums, const QString& client, const QString& kept) {
        albums += leftAlbums(session.reports);
        albums.removeAll(kept);
        albums.removeDuplicates();
        if (albums.isEmpty() || client.isEmpty()) return;
        for (const auto& key : std::as_const(albums)) {
            Error ignored;
            deleteFromPage(session, {{"albumDeletehash", key}, {"clientId", client}}, ignored);
        }
    }
    // After an upload that didn't finish: the albums its attempts made are deleted, from inside Imgur's page,
    // in a new headless session when the window is gone. Best effort: they hold no image.
    void tidy(std::unique_ptr<Session>& session, QStringList albums) {
        if (session) albums += leftAlbums(session->reports);
        albums.removeDuplicates();
        if (albums.isEmpty() || client_.isEmpty()) return;
        Error ignored;
        if (!session || session->gone()) {
            if (session) session->close();
            session = start(false, true, ignored);
            Page page;
            if (!session || !session->navigate(upload_page(), ignored) || !waitReady(*session, page, ignored)) return;
        }
        for (const auto& key : std::as_const(albums)) deleteFromPage(*session, {{"albumDeletehash", key}, {"clientId", client_}}, ignored);
    }
    // A session on the destination's profile (the signed-in one, or this run's own).
    std::unique_ptr<Session> start(bool visible, bool allowList, Error& error) {
        Session::Options options;
        options.browser = browser_;
        options.profile = profile_;
        options.visible = visible;
        options.allowList = allowList;
        options.fixtureOrigin = isLoopbackUrl(upload_page()) ? QUrl(upload_page()) : QUrl();
        options.environment = env_;
        options.cancelled = &cancelled;
        return Session::start(options, error);
    }

    QJsonObject upload(Error& error, bool& uncertain) {
        const auto artifact = Artifact::fromJson(request_.value("artifact").toObject());
        const auto name = request_.value("candidate").toString(artifact.name);
        auto session = open(false, true, signedIn(destination_.settings), error);
        if (!session) { finish(session); return {{"status", "failed"}}; }
        QJsonObject result{{"status", "failed"}};
        Page page;
        QStringList albums;
        if (session->navigate(upload_page(), error) && waitReady(*session, page, error)) {
            const auto path = stage(artifact.path, name, error);
            if (!error) {
                QJsonObject sent;
                // Signed in, a profile whose sign-in lapsed goes to the visible window before anything is sent.
                auto outcome = signedIn(destination_.settings) && !page.authed ? Sent::SignIn : send(*session, path, artifact.bytes, false, sent, error, uncertain);
                if (outcome == Sent::Challenge || outcome == Sent::SignIn) outcome = handOff(session, outcome, path, artifact.bytes, sent, error, uncertain, albums);
                if (outcome == Sent::Uploaded) {
                    const auto r = receipt(sent, artifact, error);
                    if (!error) { result = {{"status", "uploaded"}, {"receipt", r}}; uncertain = false; }
                    else uncertain = true;
                    dropAlbums(*session, albums, sent.value("clientId").toString(), sent.value("album").toObject().value("deletehash").toString());
                } else if (!uncertain) tidy(session, albums);
            }
        }
        finish(session);
        if (error && uncertain) result["status"] = "unknown";
        return result;
    }

    // Imgur's delete calls from inside its own page, as its delete button makes them. With the
    // client ID the upload's page used; without one, Imgur's delete page, which takes the image only.
    QJsonObject deleteFromPage(Session& session, const QJsonObject& reference, Error& error) {
        const auto client = reference.value("clientId").toString();
        QString script;
        if (!client.isEmpty())
            script = QString(R"JS((async () => {
  const del = async (kind, hash) => {
    if (!hash) return null;
    try { const r = await fetch('https://api.imgur.com/3/' + kind + '/' + encodeURIComponent(hash) + '?client_id=' + encodeURIComponent(%1), { method: 'DELETE', credentials: 'include' });
      const t = await r.text(); return { s: r.status, b: t.slice(0, 2048) }; } catch (e) { return { s: 0, b: String(e).slice(0, 200) }; }
  };
  return JSON.stringify({ image: await del('image', %2), album: await del('album', %3) });
})())JS").arg(literal(client), literal(reference.value("deletehash").toString()), literal(reference.value("albumDeletehash").toString()));
        else
            script = QString(R"JS((async () => {
  try { const body = new URLSearchParams({ confirm: 'true' });
    const r = await fetch('https://imgur.com/delete/' + encodeURIComponent(%1), { method: 'POST', body, credentials: 'include' });
    return JSON.stringify({ image: { s: r.status, b: '' }, album: null, page: true });
  } catch (e) { return JSON.stringify({ image: { s: 0, b: String(e).slice(0, 200) }, album: null, page: true }); }
})())JS").arg(literal(reference.value("deletehash").toString()));
        const auto raw = session.evaluate(script, 30000, error);
        return QJsonDocument::fromJson(raw.toUtf8()).object();
    }
    // Only Imgur's own yes counts: a 200 that says success, or a 404 for a key already gone.
    static bool deleted(const QJsonObject& answer) {
        if (answer.isEmpty()) return false;
        const auto s = answer.value("s").toInt();
        if (s == 404) return true;
        if (s != 200) return false;
        return QJsonDocument::fromJson(answer.value("b").toString().toUtf8()).object().value("success").toBool();
    }
    // What the image link says now: own (200), missing (redirect to Imgur's removed image), unknown.
    QString linkState(const QString& link, QJsonObject* seen = nullptr) {
        QNetworkAccessManager network;
        QNetworkRequest request{QUrl(link)};
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(20000);
        auto* reply = network.head(request);
        QEventLoop loop;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QTimer::singleShot(25000, &loop, &QEventLoop::quit);
        loop.exec();
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        // The raw header: Qt leaves a relative Location unparsed.
        const auto location = reply->url().resolved(QUrl(QString::fromLatin1(reply->rawHeader("Location"))));
        if (seen) *seen = {{"httpStatus", status}, {"network", int(reply->error())}, {"location", location.path().left(64)}};
        reply->deleteLater();
        if (status == 200) return QStringLiteral("own");
        if ((status >= 300 && status < 400 && location.path().contains("removed")) || status == 404) return QStringLiteral("missing");
        return QStringLiteral("unknown");
    }
    QJsonObject remove(Error& error, bool& uncertain) {
        const auto expected = StorageReceipt::fromJson(request_.value("receipt").toObject());
        auto progress = request_.value("progress").toObject();
        const auto target = expected.toJson();
        if (progress.contains("target") && progress["target"].toObject() != target) return {{"status", "changed"}, {"progress", progress}};
        progress["schemaVersion"] = 1;
        progress["target"] = target;
        const auto previousPhase = progress.value("phase");
        if (previousPhase.toString() == "done") return {{"status", "removed"}, {"progress", progress}};
        auto reference = expected.objectReference;
        if (reference.value("deletehash").toString().isEmpty()) {
            error = {"delete_unsupported", "Imgur didn't return a delete key for this upload, so put.gd can't delete it.", {}};
            return {{"status", "unsupported_safe_removal"}, {"progress", progress}};
        }
        // A Retry after the image went deletes only what is left: its album.
        // An attempt that stopped while it deleted only the album had already deleted the image.
        const bool imageAlreadyGone = previousPhase.toString() == "image_deleted" || previousPhase.toString() == "album_intent";
        if (imageAlreadyGone) reference.remove("deletehash");
        progress["phase"] = imageAlreadyGone ? QStringLiteral("album_intent") : QStringLiteral("delete_intent");
        if (auto e = stdio.checkpoint(progress)) { error = e; progress["phase"] = previousPhase; return {{"status", "failed"}, {"progress", progress}}; }
        auto session = open(false, true, reference.value("account").toString() == "signedIn", error);
        if (!session) { finish(session); progress["phase"] = previousPhase; return {{"status", "failed"}, {"progress", progress}}; }
        Page page;
        QJsonObject answers;
        bool sentDelete = false;
        if (session->navigate(upload_page(), error) && waitReady(*session, page, error)) { sentDelete = true; answers = deleteFromPage(*session, reference, error); }
        finish(session);
        // Once the delete calls may have gone out, a lost answer leaves the outcome unknown.
        const bool imageGone = imageAlreadyGone || deleted(answers.value("image").toObject());
        // Without the client ID Imgur's page used, only the image can be deleted; its album stays, and the progress says so.
        const bool albumDeletable = !reference.value("albumDeletehash").toString().isEmpty() && !reference.value("clientId").toString().isEmpty();
        const bool albumGone = !albumDeletable || deleted(answers.value("album").toObject());
        const auto state = imageAlreadyGone ? QStringLiteral("missing") : linkState(expected.directUrl);
        if (state == "own") {
            const auto s = answers.value("image").toObject().value("s").toInt();
            error = {s == 403 ? QStringLiteral("imgur_delete_refused") : QStringLiteral("imgur_outcome_unknown"),
                     QString("Imgur didn't delete the image (HTTP %1). Select Retry deletion to try again.").arg(s), {{"httpStatus", s}}};
            progress["phase"] = previousPhase;
            return {{"status", "failed"}, {"progress", progress}};
        }
        // The image is gone when Imgur said so or its link now says so; neither leaves it unknown.
        if (!imageGone && state != "missing") {
            uncertain = sentDelete;
            if (!error) error = {"imgur_outcome_unknown", "Imgur didn't confirm the deletion. The image may still be there. Select Retry deletion to try again.", {}};
            else error = {"imgur_outcome_unknown", "put.gd lost Imgur's answer to the deletion. The image may still be there. Select Retry deletion to try again.", {}};
            return {{"status", uncertain ? "unknown" : "failed"}, {"progress", progress}};
        }
        if (!albumGone) {
            // The image went; its empty album didn't (yet). Retry deletes only the album.
            progress["phase"] = "image_deleted";
            if (auto e = stdio.checkpoint(progress)) { error = e; return {{"status", "unknown"}, {"progress", progress}}; }
            error = {"imgur_album_left", "The image is deleted from Imgur, but its empty album isn't yet. Select Retry deletion to delete the album too.", {}};
            return {{"status", "failed"}, {"progress", progress}};
        }
        error = {};
        progress["phase"] = "done";
        progress["albumDeleted"] = albumDeletable || reference.value("albumDeletehash").toString().isEmpty();
        if (auto e = stdio.checkpoint(progress)) { error = e; return {{"status", "unknown"}, {"progress", progress}}; }
        return {{"status", state == "missing" && !imageGone ? "missing" : "removed"}, {"progress", progress}};
    }
    QJsonObject stat(Error& error) {
        const auto receipt = StorageReceipt::fromJson(request_.value("receipt").toObject());
        if (acceptedLink(receipt.directUrl, destination_.settings).isEmpty()) { error = {"imgur_protocol", "This History item has no Imgur link.", {}}; return {}; }
        QJsonObject seen;
        const auto status = linkState(receipt.directUrl, &seen);
        seen["status"] = status;
        return seen;
    }
    QJsonObject testDestination(Error& error) {
        auto session = open(false, true, signedIn(destination_.settings), error);
        QJsonObject result{{"uploaded", false}};
        if (!session) { finish(session); return result; }
        result["browser"] = browser_.toJson();
        if (const auto d = defaultBrowser(env_)) result["defaultBrowser"] = d->toJson();
        Page page;
        if (session->navigate(upload_page(), error) && waitReady(*session, page, error)) {
            result["pageReady"] = page.ready;
            // Imgur is asking for a check right now: the next upload opens put.gd's window for it.
            result["checkAsked"] = page.captcha;
            result["signedIn"] = page.authed;
            if (signedIn(destination_.settings) && !page.authed)
                error = {"imgur_sign_in_required", "Imgur's page opened, but this browser profile isn't signed in. Select Sign in.", {}};
        }
        finish(session);
        return result;
    }
    static constexpr int syntheticSide = 32;
    // A small synthetic PNG, different each time (random pixels).
    static QByteArray syntheticPng() {
        const auto crc = [](const QByteArray& bytes) {
            static quint32 table[256];
            static bool made = false;
            if (!made) { for (quint32 n = 0; n < 256; ++n) { quint32 c = n; for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1; table[n] = c; } made = true; }
            quint32 c = 0xffffffffu;
            for (const auto b : bytes) c = table[(c ^ quint8(b)) & 0xff] ^ (c >> 8);
            return c ^ 0xffffffffu;
        };
        const auto chunk = [&](const QByteArray& type, const QByteArray& data) {
            QByteArray out(4, '\0');
            qToBigEndian<quint32>(quint32(data.size()), out.data());
            const auto body = type + data;
            QByteArray tail(4, '\0');
            qToBigEndian<quint32>(crc(body), tail.data());
            return out + body + tail;
        };
        constexpr int side = syntheticSide;
        QByteArray header(13, '\0');
        qToBigEndian<quint32>(side, header.data());
        qToBigEndian<quint32>(side, header.data() + 4);
        header[8] = 8; header[9] = 2; // 8-bit RGB
        QByteArray raw;
        for (int y = 0; y < side; ++y) { raw.append('\0'); for (int x = 0; x < side * 3; ++x) raw.append(char(QRandomGenerator::system()->bounded(256))); }
        const auto deflated = qCompress(raw).mid(4); // qCompress: a 4-byte length, then a zlib stream
        return QByteArray("\x89PNG\r\n\x1a\n", 8) + chunk("IHDR", header) + chunk("IDAT", deflated) + chunk("IEND", {});
    }
    // Uploads a synthetic PNG, fetches it back by its link, then deletes it and its album.
    QJsonObject testUpload(Error& error, bool& uncertain) {
        QJsonObject result{{"uploaded", false}};
        auto session = open(false, true, signedIn(destination_.settings), error);
        if (!session) { finish(session); return result; }
        result["browser"] = browser_.toJson();
        if (const auto d = defaultBrowser(env_)) result["defaultBrowser"] = d->toJson();
        Page page;
        if (!session->navigate(upload_page(), error) || !waitReady(*session, page, error) ) { finish(session); return result; }
        if (signedIn(destination_.settings) && !page.authed) {
            finish(session);
            error = {"imgur_sign_in_required", "This Imgur destination uploads to your account, but put.gd's browser profile isn't signed in. Select Sign in in Destinations → Imgur.", {}};
            return result;
        }
        const auto png = syntheticPng();
        const auto path = run_ + "/putgd-test.png";
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(png) != png.size()) { finish(session); error = {"imgur_browser_profile_denied", "put.gd couldn't write the test image.", {}}; return result; }
        file.close();
        Artifact artifact;
        artifact.path = path; artifact.bytes = png.size(); artifact.name = "putgd-test.png";
        QJsonObject sent;
        QStringList albums;
        auto outcome = send(*session, path, png.size(), false, sent, error, uncertain);
        if (outcome == Sent::Challenge || outcome == Sent::SignIn) outcome = handOff(session, outcome, path, png.size(), sent, error, uncertain, albums);
        QJsonObject reference;
        if (outcome != Sent::Uploaded && !uncertain) tidy(session, albums);
        if (outcome == Sent::Uploaded && !error) {
            dropAlbums(*session, albums, sent.value("clientId").toString(), sent.value("album").toObject().value("deletehash").toString());
            const auto r = receipt(sent, artifact, error);
            if (!error) {
                const auto parsed = StorageReceipt::fromJson(r);
                reference = parsed.objectReference;
                result["uploaded"] = true;
                result["link"] = parsed.directUrl;
                result["format"] = reference.value("type");
                // The link serves the image itself.
                QNetworkAccessManager network;
                QNetworkRequest request{QUrl(parsed.directUrl)};
                request.setTransferTimeout(20000);
                auto* reply = network.get(request);
                QEventLoop loop;
                QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
                loop.exec();
                const auto bytes = reply->read(4 * 1024 * 1024);
                result["linkStatus"] = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                result["linkBytes"] = double(bytes.size());
                // The link serves this image: a PNG of the test image's own size (Imgur re-encodes, so the bytes differ).
                const bool png200 = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200 && bytes.startsWith("\x89PNG\r\n\x1a\n") && bytes.size() >= 24;
                result["linkIsImage"] = png200 && qFromBigEndian<quint32>(bytes.constData() + 16) == quint32(syntheticSide) && qFromBigEndian<quint32>(bytes.constData() + 20) == quint32(syntheticSide);
                result["linkSame"] = bytes == png;
                reply->deleteLater();
                // Then it goes again, with its album: a test leaves nothing behind.
                Error removal;
                const auto answers = deleteFromPage(*session, reference, removal);
                result["imageDeleted"] = !removal && deleted(answers.value("image").toObject());
                result["albumDeleted"] = !removal && (reference.value("albumDeletehash").toString().isEmpty() || deleted(answers.value("album").toObject()));
                result["clientIdSeen"] = !reference.value("clientId").toString().isEmpty();
            }
        }
        finish(session);
        if (result["uploaded"].toBool()) {
            const auto state = linkState(result["link"].toString());
            result["linkAfterDelete"] = state;
            if (state != "missing") error = {"imgur_outcome_unknown", "The test image uploaded, but put.gd couldn't confirm it was deleted. Open its link to check: " + result["link"].toString(), {}};
            else if (!result["albumDeleted"].toBool()) error = {"imgur_outcome_unknown", "The test image was deleted, but its empty Imgur album may still be there.", {}};
            else if (!result["linkIsImage"].toBool()) error = {"imgur_layout_changed", "Imgur's link didn't serve the test image back.", {}};
        }
        return result;
    }
    QJsonObject signIn(Error& error) {
        if (!signedIn(destination_.settings)) { error = {"config_invalid", "Choose Signed in for this Imgur destination first.", {}}; return {}; }
        // A person signs in, perhaps with Google or Apple: no allow-list, and a visible window.
        auto session = open(true, false, true, error);
        if (!session) { finish(session); return {{"signedIn", false}}; }
        bool authed = false;
        if (session->navigate(QStringLiteral("https://imgur.com/signin"), error)) {
            // Until the profile is signed in, or the person closes the window, or cancels.
            while (session->pump(1000)) {
                Error e;
                const auto raw = session->evaluate(QStringLiteral("JSON.stringify(/(?:^|;\\s*)is_authed=1/.test(document.cookie))"), 5000, e);
                if (!e && raw == "true") { authed = true; break; }
            }
        }
        finish(session);
        if (cancelled.load() && !authed) error = stoppedError();
        return {{"signedIn", authed}};
    }
    QJsonObject signOut(Error& error) {
        // Every place a sign-in for this destination can be, whichever browser made it and whether or not that
        // browser is still installed: a removed browser's profile still holds the sign-in.
        bool removed = false, left = false;
        QStringList linked;
        for (const auto& profile : signInProfiles(destination_.profileId, env_, &linked)) {
            if (QDir(profile).removeRecursively()) removed = true;
            else left = true;
        }
        // A folder that stayed may still hold the sign-in: never said to be signed out.
        if (!linked.isEmpty()) {
            error = {"imgur_browser_profile_denied", QStringLiteral("put.gd didn't delete this destination's Imgur sign-in at %1, because that folder is a link to another place. Delete it yourself, then select Sign out again.").arg(linked.first()), {}};
            return {{"profileRemoved", removed}};
        }
        if (left) {
            error = {"imgur_browser_profile_denied", "put.gd couldn't delete all of this destination's Imgur sign-in. Close any browser window using it, then select Sign out again.", {}};
            return {{"profileRemoved", removed}};
        }
        return {{"signedIn", false}, {"profileRemoved", removed}};
    }
};
}
}

int main(int argc, char** argv) {
    // A browser that went away answers a write with EPIPE, not a signal that ends the worker. Every browser
    // gets SIGPIPE back at its default before it starts.
    std::signal(SIGPIPE, SIG_IGN);
    return putgd::imgur::stdio.run(argc, argv, "putgd-imgur-worker", putgd::buildManifestJson(), putgd::useHostCaBundle,
        [](QJsonObject& request, putgd::Error& error, bool& uncertain) {
            putgd::imgur::Worker worker(request);
            request = {};
            return worker.run(error, uncertain);
        });
}
