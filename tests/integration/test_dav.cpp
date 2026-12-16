// The Nextcloud TLS refusal uses PUTGD_TEST_NEXTCLOUD_UNTRUSTED_URL,
// PUTGD_TEST_NEXTCLOUD_USER and PUTGD_TEST_NEXTCLOUD_PASSWORD_FILE.
// The WebDAV session test runs against a private loopback server.
// Passwords are read from their files inside this process and never printed. A lab certificate
// authority is trusted the way the AppImage trusts the host's: PUTGD_CA_BUNDLE.
#include "storage/dav/DavProvider.h"
#include "core/CaBundle.h"
#include "core/Operation.h"
#include "fixtures/ChildProcesses.h"
#include <QCryptographicHash>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <atomic>
using namespace putgd;
namespace {
QString env(const char* name) { return qEnvironmentVariable(name); }
QString secret(const char* name) {
    QFile file(env(name));
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(file.readAll()).trimmed();
}
// A GET as a visitor: no credentials, no cookies kept; the lab CA trusted like the worker trusts it.
QByteArray fetch(const QUrl& url, int* status = nullptr) {
    QNetworkAccessManager nam;
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    auto* reply = nam.get(request);
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    if (status) *status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto body = reply->readAll();
    reply->deleteLater();
    return body;
}
}
class DavIntegrationTest final : public QObject {
    Q_OBJECT
    QTemporaryDir files_;
    CredentialStore credentials_;
    Error bound_; // the binding inspection's outcome for the last nextcloud() destination
    QString run_ = "putgd-it-" + QUuid::createUuid().toString(QUuid::Id128).left(12);
    Destination nextcloud(const QString& server, const QString& folder) {
        auto settings = dav::nextcloudDefaults();
        settings["server"] = server;
        settings["folder"] = folder;
        Destination d{dav::nextcloudId, "it-nextcloud", "r1", settings, {{"mode", "session"}, {"reference", QJsonValue::Null}}};
        // Bound to this server, as a store from Settings binds them.
        credentials_.setSession(d.profileId, {env("PUTGD_TEST_NEXTCLOUD_USER"), secret("PUTGD_TEST_NEXTCLOUD_PASSWORD_FILE"), dav::binding(settings, dav::nextcloudId)});
        // A password stored by hand is bound to its account before anything uses it, as Test does.
        DavProvider binder(credentials_, dav::nextcloudId);
        binder.bindThen(d, [](auto work, auto done) { Error e; auto r = work(e); done(e, r); }, {}, [this](Error e) { bound_ = e; });
        return d;
    }
    Artifact artifact(const QString& name, const QByteArray& bytes, const QString& mime = "application/octet-stream") {
        Artifact a;
        a.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        a.path = files_.filePath(a.id);
        QFile file(a.path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) qFatal("synthetic file");
        a.name = name;
        a.mime = mime;
        a.bytes = bytes.size();
        a.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        return a;
    }
    UploadResult upload(DavProvider& provider, const Destination& d, const Artifact& a) {
        UploadRequest request;
        request.destination = d;
        request.artifact = a;
        request.candidate = a.name;
        request.publicationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        request.condition = "absent";
        request.cancellation = std::make_shared<std::atomic_bool>(false);
        request.checkpoint = [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); };
        UploadResult out;
        provider.upload(request, [&](UploadResult r) { out = r; });
        return out;
    }
private slots:
    // This process's own visitor requests trust the lab CA as the worker does.
    void initTestCase() { useHostCaBundle(); }
    void nextcloudUntrustedCertificate() {
        if (env("PUTGD_TEST_NEXTCLOUD_UNTRUSTED_URL").isEmpty()) QSKIP("PUTGD_TEST_NEXTCLOUD_UNTRUSTED_URL names no server");
        DavProvider provider(credentials_, dav::nextcloudId);
        const auto d = nextcloud(env("PUTGD_TEST_NEXTCLOUD_UNTRUSTED_URL"), "putgd-it/" + run_);
        // The first request with a hand-stored password is the inspection that binds it (Test runs it
        // first too): that is where an untrusted certificate is refused.
        const auto error = bound_;
        QCOMPARE(error.code, QStringLiteral("webdav_tls_failed"));
        QVERIFY2(error.message.contains("doesn't trust") && error.message.contains("SHA-256") && error.message.contains("sudo"), qPrintable(error.message));
    }
    // #2397: offline loopback WebDAV test verifying openSession keeps one putgd-webdav-worker
    // and its keep-alive HTTP/1.1 connection across checkName, upload and stat, isolates distinct
    // credentials, stays one-shot outside a session, and exits cleanly when the session ends.
    void sessionKeepsOneWebDavWorkerUntilItEnds() {
        QTemporaryDir serverDir;
        QVERIFY(serverDir.isValid());
        const QString scriptPath = serverDir.filePath("dav_loopback.py");
        const QByteArray serverPy =
            "import base64, http.server, json, socketserver, sys\n"
            "files = {}\n"
            "conns = {'count': 0}\n"
            "class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):\n"
            "    daemon_threads = True\n"
            "    def get_request(self):\n"
            "        req, addr = super().get_request()\n"
            "        conns['count'] += 1\n"
            "        return req, addr\n"
            "class Handler(http.server.BaseHTTPRequestHandler):\n"
            "    protocol_version = 'HTTP/1.1'\n"
            "    def log_message(self, *args): pass\n"
            "    def _send(self, code, body=b'', headers=None):\n"
            "        self.send_response(code)\n"
            "        self.send_header('Content-Length', str(len(body)))\n"
            "        if headers:\n"
            "            for k, v in headers.items(): self.send_header(k, v)\n"
            "        self.end_headers()\n"
            "        if body: self.wfile.write(body)\n"
            "    def _auth_user(self):\n"
            "        h = self.headers.get('Authorization', '')\n"
            "        if not h.startswith('Basic '): return ''\n"
            "        raw = base64.b64decode(h[6:]).decode('utf-8')\n"
            "        return raw\n"
            "    def do_GET(self):\n"
            "        if self.path == '/__state':\n"
            "            self._send(200, json.dumps({'connections': conns['count']}).encode(), {'Content-Type': 'application/json'})\n"
            "            return\n"
            "        rec = files.get((self._auth_user(), self.path))\n"
            "        if rec and self.headers.get('If-Match') == rec['etag']:\n"
            "            self._send(200, rec['data'])\n"
            "            return\n"
            "        self._send(404)\n"
            "    def do_PROPFIND(self):\n"
            "        n = int(self.headers.get('Content-Length', '0'))\n"
            "        if n: self.rfile.read(n)\n"
            "        auth = self._auth_user()\n"
            "        if auth not in ('alice:secret1', 'bob:secret2'):\n"
            "            self._send(401)\n"
            "            return\n"
            "        if self.path in ('/dav', '/dav/'):\n"
            "            xml = (b'<?xml version=\"1.0\"?><d:multistatus xmlns:d=\"DAV:\"><d:response>'\n"
            "                   b'<d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop>'\n"
            "                   b'<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response></d:multistatus>')\n"
            "            self._send(207, xml, {'Content-Type': 'application/xml'})\n"
            "            return\n"
            "        rec = files.get((auth, self.path))\n"
            "        if not rec:\n"
            "            self._send(404)\n"
            "            return\n"
            "        xml = (f'<?xml version=\"1.0\"?><d:multistatus xmlns:d=\"DAV:\"><d:response>'\n"
            "               f'<d:propstat><d:prop><d:getetag>{rec[\"etag\"]}</d:getetag>'\n"
            "               f'<d:getcontentlength>{rec[\"size\"]}</d:getcontentlength></d:prop>'\n"
            "               f'<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response></d:multistatus>').encode()\n"
            "        self._send(207, xml, {'Content-Type': 'application/xml'})\n"
            "    def do_PUT(self):\n"
            "        n = int(self.headers.get('Content-Length', '0'))\n"
            "        data = self.rfile.read(n) if n else b''\n"
            "        auth = self._auth_user()\n"
            "        if auth not in ('alice:secret1', 'bob:secret2'):\n"
            "            self._send(401)\n"
            "            return\n"
            "        if self.headers.get('If-None-Match') == '*' and (auth, self.path) in files:\n"
            "            self._send(412)\n"
            "            return\n"
            "        etag = '\"etag-1\"'\n"
            "        files[(auth, self.path)] = {'size': len(data), 'etag': etag, 'data': data}\n"
            "        self._send(201, b'', {'ETag': etag})\n"
            "srv = Server(('127.0.0.1', 0), Handler)\n"
            "print(srv.server_address[1], flush=True)\n"
            "srv.serve_forever()\n";
        QFile sf(scriptPath);
        QVERIFY(sf.open(QIODevice::WriteOnly));
        QCOMPARE(sf.write(serverPy), serverPy.size());
        sf.close();

        QProcess srv;
        srv.start("python3", {scriptPath});
        QVERIFY(srv.waitForStarted(5000));
        QVERIFY(srv.waitForReadyRead(5000));
        const int port = QString::fromUtf8(srv.readLine()).trimmed().toInt();
        QVERIFY(port > 0);
        struct StopServer { QProcess& p; ~StopServer() { p.terminate(); p.waitForFinished(3000); } } stopSrv{srv};

        const QString base = QStringLiteral("http://127.0.0.1:%1").arg(port);
        auto settings = dav::webdavDefaults();
        settings["address"] = base + QStringLiteral("/dav/");
        settings["allowInsecureHttp"] = true;
        Destination destA{dav::webdavId, "dav-sess-a", "r1", settings, {{"mode", "session"}, {"reference", QJsonValue::Null}}};
        Destination destB{dav::webdavId, "dav-sess-b", "r1", settings, {{"mode", "session"}, {"reference", QJsonValue::Null}}};
        CredentialStore store;
        store.setSession(destA.profileId, {"alice", "secret1", dav::binding(settings, dav::webdavId)});
        store.setSession(destB.profileId, {"bob", "secret2", dav::binding(settings, dav::webdavId)});

        DavProvider provider(store, dav::webdavId);
        const auto workers = [] { return test::childProcesses("putgd-webdav-worker"); };
        const auto connCount = [&] {
            int status = 0;
            const auto body = fetch(QUrl(base + QStringLiteral("/__state")), &status);
            return status == 200 ? QJsonDocument::fromJson(body).object()["connections"].toInt() : -1;
        };

        const Artifact art = artifact("kept-dav.txt", "webdav kept payload");
        {
            const auto sessA = provider.openSession(destA);
            NameCheck nc;
            provider.checkName(destA, art.name, [&](NameCheck r) { nc = r; });
            QVERIFY2(!nc.error, qPrintable(nc.error.code + ": " + nc.error.message));
            QCOMPARE(nc.status, QString("absent"));
            const auto keptA = workers();
            QCOMPARE(keptA.size(), 1);
            QCOMPARE(provider.diagnostics()["retainedHelpers"].toInt(), 1);

            const auto up = upload(provider, destA, art);
            QVERIFY2(up.status == QLatin1String("uploaded"), qPrintable(up.error.code + ": " + up.error.message));
            QCOMPARE(workers(), keptA);

            StatResult st;
            provider.stat(up.receipt, [&](StatResult r) { st = r; });
            QVERIFY2(st.status == QLatin1String("own"), qPrintable(st.error.code + ": " + st.error.message));
            QCOMPARE(workers(), keptA);
            auto target = art;
            target.path = files_.filePath("downloaded");
            QVERIFY(provider.receiptCapabilities(up.receipt).previewDownload);
            const auto download = provider.downloadPreviewSource(up.receipt, target, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(!download, qPrintable(download.code));
            QFile recovered(target.path);
            QVERIFY(recovered.open(QIODevice::ReadOnly));
            QCOMPARE(recovered.readAll(), QByteArray("webdav kept payload"));
            auto changed = up.receipt;
            changed.concurrencyToken = QStringLiteral("unquoted");
            QVERIFY(!provider.receiptCapabilities(changed).previewDownload);
            changed.concurrencyToken = QStringLiteral("\"different\"");
            target.path = files_.filePath("refused");
            QVERIFY(provider.downloadPreviewSource(changed, target, std::make_shared<std::atomic_bool>(false)));
            QVERIFY(!QFileInfo::exists(target.path));
            // checkName + upload + stat + recovery all reused 1 keep-alive TCP connection (plus 1 for /__state check itself).
            const int connsAfterA = connCount();
            QCOMPARE(connsAfterA, 2);

            // Second profile/user under its own session must use a separate worker (zero credential bleed).
            const auto sessB = provider.openSession(destB);
            NameCheck ncB;
            provider.checkName(destB, art.name, [&](NameCheck r) { ncB = r; });
            QVERIFY2(!ncB.error, qPrintable(ncB.error.code + ": " + ncB.error.message));
            QCOMPARE(ncB.status, QString("absent")); // Bob doesn't see Alice's file!
            QCOMPARE(workers().size(), 2);
        }
        QVERIFY(workers().isEmpty());
        QCOMPARE(provider.diagnostics()["retainedHelpers"].toInt(), 0);

        // Outside a session, requests stay one-shot.
        NameCheck oneShot;
        provider.checkName(destA, QStringLiteral("oneshot.txt"), [&](NameCheck r) { oneShot = r; });
        QVERIFY(!oneShot.error);
        QVERIFY(workers().isEmpty());
        QCOMPARE(provider.diagnostics()["retainedHelpers"].toInt(), 0);
    }
};
QTEST_GUILESS_MAIN(DavIntegrationTest)
#include "test_dav.moc"
