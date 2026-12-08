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
  text: ((document.body && document.body.innerText) || '').slice(0, 600)
}))JS";

struct Page {
    bool ready = false, authed = false, large = false, captcha = false;
    QString text;
};
Page readPage(Session& session, Error& error) {
    const auto raw = session.evaluate(QString::fromUtf8(pageState), 10000, error);
    const auto o = QJsonDocument::fromJson(raw.toUtf8()).object();
    return {o.value("ready").toBool(), o.value("authed").toBool(), o.value("large").toBool(), o.value("captcha").toBool(), o.value("text").toString()};
}
Error regionError() {
    return {"imgur_unavailable_region", "Imgur isn't available in your region, so put.gd can't upload there. Choose another destination.", {}};
}
Error challengeError() {
    return {"imgur_challenge", "Imgur wants to check that a person is uploading. Upload one image at imgur.com in your browser to clear it, or sign in to Imgur in Settings → Destinations, then try again.", {}};
}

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
    QString run_, profile_;

    QString upload_page() const { return destination_.settings.value("uploadUrl").toString(uploadUrl); }
    QJsonObject detectBrowsers() {
        QJsonArray list;
        for (const auto& b : detect(env_)) list.append(b.toJson());
        return {{"browsers", list}};
    }
    // The browser, its profile (the destination's signed-in one, or a throwaway one), and a session
    // on Imgur's upload page with the page ready.
    std::unique_ptr<Session> open(bool visible, bool allowList, bool persistent, Error& error) {
        browser_ = choose(destination_.settings, env_, error);
        if (error) return {};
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
        Session::Options options;
        options.browser = browser_;
        options.profile = profile_;
        options.visible = visible;
        options.allowList = allowList;
        options.environment = env_;
        options.cancelled = &cancelled;
        return Session::start(options, error);
    }
    void finish(std::unique_ptr<Session>& session) {
        if (session) session->close();
        session.reset();
        // The throwaway profile and any staged copy of the file go with the run.
        if (!run_.isEmpty()) QDir(run_).removeRecursively();
        run_.clear();
    }
    bool waitReady(Session& session, Page& page, Error& error) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < 30000) {
            if (!session.pump(250)) { error = cancelled.load() ? stoppedError() : Error{"imgur_browser_closed", "The browser closed before Imgur's page loaded.", {}}; return false; }
            Error e;
            page = readPage(session, e);
            if (e) continue;
            if (page.ready) return true;
            if (page.text.contains("not available in your region", Qt::CaseInsensitive) || page.text.contains("not viewable in your region", Qt::CaseInsensitive)) { error = regionError(); return false; }
            if (page.captcha) { error = challengeError(); return false; }
        }
        error = {"imgur_layout_changed", "Imgur's upload page didn't offer its file input. Imgur may have changed it; put.gd needs an update before it can upload there.", {}};
        return false;
    }
    // The path the browser reads the file from: a Snap browser sees neither /tmp nor hidden folders,
    // so it gets a copy in its own folder.
    QString stage(const QString& path, const QString& name, Error& error) {
        if (browser_.snap.isEmpty()) return path;
        const auto staged = run_ + "/" + (name.isEmpty() ? QFileInfo(path).fileName() : QFileInfo(name).fileName());
        if (!QFile::copy(path, staged)) { error = {"imgur_browser_profile_denied", "put.gd couldn't hand the file to the Snap browser.", {}}; return {}; }
        return staged;
    }

    struct Answer { int status = -1; QJsonObject body; QString auth, url; bool seen = false; };
    static Answer answer(const QList<QJsonObject>& reports, const QString& method, const QString& path) {
        Answer a;
        for (const auto& r : reports) {
            const QUrl url(r.value("u").toString());
            if (r.value("m").toString().compare(method, Qt::CaseInsensitive) != 0 || !url.path().startsWith(path)) continue;
            a.seen = true;
            a.status = r.value("s").toInt();
            a.body = QJsonDocument::fromJson(r.value("b").toString().toUtf8()).object();
            a.auth = r.value("a").toString();
            a.url = r.value("u").toString();
        }
        return a;
    }
    // The client ID Imgur's own page used: its Authorization header, else the client_id in the call's address.
    static QString clientIdOf(const Answer& a) {
        if (a.auth.startsWith(QLatin1String("Client-ID "), Qt::CaseInsensitive)) return a.auth.mid(10).trimmed().left(64);
        return QUrlQuery(QUrl(a.url)).queryItemValue(QStringLiteral("client_id")).left(64);
    }
    Error refused(const Answer& a, const QString& step) const {
        if (a.status == 429) return {"imgur_rate_limited", "Imgur is limiting uploads from your network right now. Wait a while, then try again.", {{"httpStatus", a.status}, {"requestStage", step}}};
        const auto said = quotable(a.body.value("data").toObject().value("error").toVariant().toString());
        return {"imgur_upload_refused", QString("Imgur refused the upload (HTTP %1)%2").arg(a.status).arg(said.isEmpty() ? QStringLiteral(".") : ": " + said + "."), {{"httpStatus", a.status}, {"requestStage", step}}};
    }

    // Puts the file into the page and waits for Imgur's answers. `uncertain` once the file may have gone.
    QJsonObject send(Session& session, const QString& path, qint64 bytes, Error& error, bool& uncertain) {
        stdio.progress("uploading", 0, bytes);
        if (!session.setFile("#file-input", path, error)) return {};
        uncertain = true;
        const qint64 budget = destination_.settings.value("requestTimeoutMs").toInt(180000);
        QElapsedTimer timer; timer.start();
        qint64 lastCheck = 0;
        for (;;) {
            if (!session.pump(250)) {
                if (cancelled.load()) { error = stoppedError(); error.message += " after the file was handed to Imgur. It may already be uploaded."; return {}; }
                error = {"imgur_outcome_unknown", "The browser closed while Imgur was uploading, so the image may already be on Imgur. Check your links, or select Retry upload (this may upload a second copy).", {}};
                return {};
            }
            const auto captcha = answer(session.reports, "POST", "/3/upload/checkcaptcha");
            if (captcha.seen && (captcha.body.value("data").toObject().value("OverLimit").toInt() == 1 || captcha.body.value("data").toObject().value("overLimits").toInt() == 1)) {
                uncertain = false; error = challengeError(); return {};
            }
            const auto album = answer(session.reports, "POST", "/3/album");
            if (album.seen && album.status != 200) { uncertain = false; error = refused(album, "album"); return {}; }
            const bool uploadSeen = [&] { for (const auto& r : session.reports) if (QUrl(r.value("u").toString()).path() == "/3/upload" && r.value("m").toString().compare("POST", Qt::CaseInsensitive) == 0) return true; return false; }();
            if (uploadSeen) {
                // The checkcaptcha call shares the prefix; the upload itself is exactly /3/upload.
                Answer exact;
                for (const auto& r : session.reports)
                    if (QUrl(r.value("u").toString()).path() == "/3/upload" && r.value("m").toString().compare("POST", Qt::CaseInsensitive) == 0) {
                        exact.seen = true; exact.status = r.value("s").toInt(); exact.body = QJsonDocument::fromJson(r.value("b").toString().toUtf8()).object(); exact.auth = r.value("a").toString(); exact.url = r.value("u").toString();
                    }
                if (exact.status != 200) {
                    // A 4xx is a refusal; nothing was stored. A 5xx or a lost reply leaves it unknown.
                    if (exact.status >= 400 && exact.status < 500) { uncertain = false; error = refused(exact, "upload"); return {}; }
                    error = {"imgur_outcome_unknown", QString("Imgur didn't confirm the upload (HTTP %1), so the image may already be on Imgur. Check your links, or select Retry upload (this may upload a second copy).").arg(exact.status), {{"httpStatus", exact.status}}};
                    return {};
                }
                stdio.progress("finalizing", bytes, bytes);
                // Let the page attach the image to its album (the album's cover call), briefly.
                QElapsedTimer wait; wait.start();
                while (wait.elapsed() < 3000 && !answer(session.reports, "PUT", "/3/album").seen && session.pump(200)) {}
                return {{"upload", exact.body.value("data").toObject()}, {"album", album.body.value("data").toObject()}, {"clientId", clientIdOf(exact).isEmpty() ? clientIdOf(album) : clientIdOf(exact)}};
            }
            // Refusals the page shows without a request.
            if (timer.elapsed() - lastCheck > 1000) {
                lastCheck = timer.elapsed();
                Error e;
                const auto page = readPage(session, e);
                if (!e && page.large) { uncertain = false; error = {"imgur_sign_in_required", "Imgur takes images this large only from a signed-in account. Sign in to Imgur in Settings → Destinations, or upload a smaller image.", {}}; return {}; }
                if (!e && page.text.contains("can't upload that type of file", Qt::CaseInsensitive)) { uncertain = false; error = {"destination_type_unsupported", "Imgur doesn't accept this type of file.", {}}; return {}; }
                if (!e && page.captcha) { uncertain = false; error = challengeError(); return {}; }
                // Nothing went out at all: the page no longer works the way put.gd expects.
                if (!album.seen && timer.elapsed() > 20000) {
                    uncertain = false;
                    error = {"imgur_layout_changed", "Imgur's upload page didn't start the upload. Imgur may have changed it; put.gd needs an update before it can upload there.", {}};
                    return {};
                }
            }
            if (timer.elapsed() > budget) {
                error = {"imgur_outcome_unknown", "Imgur didn't answer the upload in time, so the image may already be on Imgur. Check your links, or select Retry upload (this may upload a second copy).", {}};
                return {};
            }
        }
    }
    // The receipt for what Imgur answered, or an error when its answer isn't one put.gd trusts.
    QJsonObject receipt(const QJsonObject& sent, const Artifact& artifact, Error& error) {
        const auto data = sent.value("upload").toObject();
        const auto album = sent.value("album").toObject();
        const auto link = acceptedLink(data.value("link").toString(), destination_.settings);
        const auto deletehash = data.value("deletehash").toString();
        static const QRegularExpression keyShape(QStringLiteral("^[A-Za-z0-9]{5,40}$"));
        if (link.isEmpty() || !keyShape.match(deletehash).hasMatch()) {
            error = {"imgur_layout_changed", "Imgur answered the upload, but not with a link and delete key put.gd trusts. The image may be on Imgur; check imgur.com.", {}};
            return {};
        }
        StorageReceipt receipt;
        receipt.destination = destination_;
        receipt.directUrl = link;
        receipt.publicationId = request_.value("publicationId").toString();
        receipt.concurrencyToken = request_.value("objectReference").toObject().value("nonce").toString();
        QJsonObject reference{{"schemaVersion", 1}, {"imageId", imageId(link)}, {"deletehash", deletehash}, {"url", link},
                              {"type", data.value("type").toString()}, {"bytes", data.value("size").toDouble()}, {"sha256", artifact.sha256},
                              {"account", signedIn(destination_.settings) ? "signedIn" : "anonymous"}, {"browser", kindName(browser_.kind)}};
        const auto albumHash = album.value("deletehash").toString();
        if (keyShape.match(albumHash).hasMatch()) { reference["albumId"] = album.value("id").toString().left(32); reference["albumDeletehash"] = albumHash; }
        if (const auto client = sent.value("clientId").toString(); !client.isEmpty() && keyShape.match(client).hasMatch()) reference["clientId"] = client;
        receipt.objectReference = reference;
        return receipt.toJson();
    }
    bool requireSignIn(Session& session, const Page& page, Error& error) {
        Q_UNUSED(session);
        if (!signedIn(destination_.settings) || page.authed) return true;
        error = {"imgur_sign_in_required", "This Imgur destination uploads to your account, but the browser profile isn't signed in. Select Sign in in Settings → Destinations → Imgur.", {}};
        return false;
    }

    QJsonObject upload(Error& error, bool& uncertain) {
        const auto artifact = Artifact::fromJson(request_.value("artifact").toObject());
        const auto name = request_.value("candidate").toString(artifact.name);
        auto session = open(false, true, signedIn(destination_.settings), error);
        if (!session) { finish(session); return {{"status", "failed"}}; }
        QJsonObject result{{"status", "failed"}};
        Page page;
        if (session->navigate(upload_page(), error) && waitReady(*session, page, error) && requireSignIn(*session, page, error)) {
            const auto path = stage(artifact.path, name, error);
            if (!error) {
                const auto sent = send(*session, path, artifact.bytes, error, uncertain);
                if (!error) {
                    const auto r = receipt(sent, artifact, error);
                    if (!error) { result = {{"status", "uploaded"}, {"receipt", r}}; uncertain = false; }
                    else uncertain = true;
                }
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
    try { const r = await fetch(`https://api.imgur.com/3/${kind}/${hash}?client_id=%1`, { method: 'DELETE', credentials: 'include' });
      const t = await r.text(); return { s: r.status, b: t.slice(0, 2048) }; } catch (e) { return { s: 0, b: String(e).slice(0, 200) }; }
  };
  return JSON.stringify({ image: await del('image', %2), album: await del('album', %3) });
})())JS").arg(client, literal(reference.value("deletehash").toString()), literal(reference.value("albumDeletehash").toString()));
        else
            script = QString(R"JS((async () => {
  try { const body = new URLSearchParams({ confirm: 'true' });
    const r = await fetch('https://imgur.com/delete/' + %1, { method: 'POST', body, credentials: 'include' });
    return JSON.stringify({ image: { s: r.status, b: '' }, album: null, page: true });
  } catch (e) { return JSON.stringify({ image: { s: 0, b: String(e).slice(0, 200) }, album: null, page: true }); }
})())JS").arg(literal(reference.value("deletehash").toString()));
        const auto raw = session.evaluate(script, 30000, error);
        return QJsonDocument::fromJson(raw.toUtf8()).object();
    }
    static bool deleted(const QJsonObject& answer) {
        if (answer.isEmpty()) return false;
        const auto s = answer.value("s").toInt();
        if (s == 404) return true;
        if (s != 200) return false;
        const auto body = QJsonDocument::fromJson(answer.value("b").toString().toUtf8()).object();
        return body.isEmpty() || body.value("success").toBool();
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
        const auto reference = expected.objectReference;
        if (reference.value("deletehash").toString().isEmpty()) {
            error = {"delete_unsupported", "Imgur didn't return a delete key for this upload, so put.gd can't delete it.", {}};
            return {{"status", "unsupported_safe_removal"}, {"progress", progress}};
        }
        progress["phase"] = "delete_intent";
        if (auto e = stdio.checkpoint(progress)) { error = e; progress["phase"] = previousPhase; return {{"status", "failed"}, {"progress", progress}}; }
        auto session = open(false, true, reference.value("account").toString() == "signedIn", error);
        if (!session) { finish(session); return {{"status", "failed"}, {"progress", progress}}; }
        Page page;
        QJsonObject answers;
        if (session->navigate(upload_page(), error) && waitReady(*session, page, error)) answers = deleteFromPage(*session, reference, error);
        finish(session);
        if (error) {
            uncertain = !answers.isEmpty();
            return {{"status", uncertain ? "unknown" : "failed"}, {"progress", progress}};
        }
        const bool imageGone = deleted(answers.value("image").toObject());
        // An album counts as deleted only when its own delete call said so; an upload without an album key had none.
        const bool albumGone = reference.value("albumDeletehash").toString().isEmpty() || deleted(answers.value("album").toObject());
        // The link says whether the image went, whatever the page's answer.
        const auto state = linkState(expected.directUrl);
        if (state == "own" || (!imageGone && state != "missing")) {
            const auto s = answers.value("image").toObject().value("s").toInt();
            uncertain = state != "own";
            error = {s == 403 ? QStringLiteral("imgur_delete_refused") : QStringLiteral("imgur_outcome_unknown"),
                     state == "own" ? QString("Imgur didn't delete the image (HTTP %1). Select Retry deletion to try again.").arg(s)
                                    : QStringLiteral("Imgur didn't confirm the deletion. The image may still be there. Select Retry deletion to try again."),
                     {{"httpStatus", s}}};
            return {{"status", uncertain ? "unknown" : "failed"}, {"progress", progress}};
        }
        progress["phase"] = "done";
        progress["albumDeleted"] = albumGone;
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
        Page page;
        if (session->navigate(upload_page(), error) && waitReady(*session, page, error)) {
            result["pageReady"] = true;
            result["signedIn"] = page.authed;
            if (signedIn(destination_.settings) && !page.authed)
                error = {"imgur_sign_in_required", "Imgur's page opened, but this browser profile isn't signed in. Select Sign in.", {}};
        }
        finish(session);
        return result;
    }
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
        constexpr int side = 32;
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
        Page page;
        if (!session->navigate(upload_page(), error) || !waitReady(*session, page, error) || !requireSignIn(*session, page, error)) { finish(session); return result; }
        const auto png = syntheticPng();
        const auto path = run_ + "/putgd-test.png";
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(png) != png.size()) { finish(session); error = {"imgur_browser_profile_denied", "put.gd couldn't write the test image.", {}}; return result; }
        file.close();
        Artifact artifact;
        artifact.path = path; artifact.bytes = png.size(); artifact.name = "putgd-test.png";
        const auto sent = send(*session, path, png.size(), error, uncertain);
        QJsonObject reference;
        if (!error) {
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
                result["linkIsImage"] = bytes.startsWith("\x89PNG") || bytes.startsWith("\xff\xd8\xff");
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
        bool removed = false;
        for (const auto& b : detect(env_)) {
            const auto profile = signInProfile(b, destination_.profileId, env_);
            if (!profile.isEmpty() && QFileInfo::exists(profile)) removed |= QDir(profile).removeRecursively();
        }
        if (const auto path = destination_.settings.value("browserPath").toString(); !path.isEmpty()) {
            const Browser b{QFileInfo(path).fileName(), path, snapName(path), kindOf(path)};
            const auto profile = signInProfile(b, destination_.profileId, env_);
            if (!profile.isEmpty() && QFileInfo::exists(profile)) removed |= QDir(profile).removeRecursively();
        }
        Q_UNUSED(error);
        return {{"signedIn", false}, {"profileRemoved", removed}};
    }
};
}
}

int main(int argc, char** argv) {
    return putgd::imgur::stdio.run(argc, argv, "putgd-imgur-worker", putgd::buildManifestJson(), putgd::useHostCaBundle,
        [](QJsonObject& request, putgd::Error& error, bool& uncertain) {
            putgd::imgur::Worker worker(request);
            request = {};
            return worker.run(error, uncertain);
        });
}
