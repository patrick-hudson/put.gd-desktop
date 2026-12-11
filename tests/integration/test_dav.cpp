// Nextcloud and WebDAV destinations (#1872) against real servers: the production provider and
// putgd-webdav-worker, never a mock. Each case runs only when its server is named:
//   PUTGD_TEST_NEXTCLOUD_URL, PUTGD_TEST_NEXTCLOUD_USER, PUTGD_TEST_NEXTCLOUD_PASSWORD_FILE
//   PUTGD_TEST_WEBDAV_URL (the collection), PUTGD_TEST_WEBDAV_USER, PUTGD_TEST_WEBDAV_PASSWORD_FILE,
//   PUTGD_TEST_WEBDAV_PUBLIC_URL (where it serves those files without signing in)
//   PUTGD_TEST_NEXTCLOUD_UNTRUSTED_URL: the same server behind a certificate this machine doesn't trust
//   PUTGD_TEST_NEXTCLOUD_SIGNIN_URL_FILE: Login Flow v2 writes its browser page here; something
//     else (tools/lab, a person) completes it within five minutes
//   PUTGD_TEST_NEXTCLOUD_EXPECT: quota, sharing_off, password or expiry, for a server set up so
// Passwords are read from their files inside this process and never printed. A lab certificate
// authority is trusted the way the AppImage trusts the host's: PUTGD_CA_BUNDLE.
#include "storage/dav/DavProvider.h"
#include "core/CaBundle.h"
#include "core/Operation.h"
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <atomic>
#include <thread>
using namespace putgd;
namespace {
QString env(const char* name) { return qEnvironmentVariable(name); }
QString secret(const char* name) {
    QFile file(env(name));
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(file.readAll()).trimmed();
}
QByteArray synthetic(qint64 bytes, quint32 seed) {
    QByteArray out(bytes, Qt::Uninitialized);
    quint32 x = seed;
    for (qint64 i = 0; i < bytes; ++i) { x = x * 1664525u + 1013904223u; out[i] = char(x >> 24); }
    return out;
}
// A GET as a visitor: no credentials, no cookies kept; the lab CA trusted like the worker trusts it.
QByteArray fetch(const QUrl& url, int* status = nullptr, const QByteArray& authorization = {}) {
    QNetworkAccessManager nam;
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    if (!authorization.isEmpty()) request.setRawHeader("Authorization", authorization);
    auto* reply = nam.get(request);
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    if (status) *status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto body = reply->readAll();
    reply->deleteLater();
    return body;
}
// A request with the account's own password, standing in for another app that changes a file.
int send(const QByteArray& verb, const QUrl& url, const QString& user, const QString& password, const QByteArray& body = {}) {
    QNetworkAccessManager nam;
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", "Basic " + (user + ':' + password).toUtf8().toBase64());
    request.setRawHeader("OCS-APIRequest", "true");
    if (verb == "POST") request.setRawHeader("Content-Type", "application/x-www-form-urlencoded");
    auto* reply = nam.sendCustomRequest(request, verb, body);
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    reply->deleteLater();
    return status;
}
DurableCheckpoint journal(QJsonArray& kept) {
    return [&kept](const QJsonObject& value, std::function<void(Error)> ack) { kept.append(value); ack({}); };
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
    Destination webdav() {
        auto settings = dav::webdavDefaults();
        settings["address"] = dav::collectionAddress(env("PUTGD_TEST_WEBDAV_URL"));
        if (!env("PUTGD_TEST_WEBDAV_PUBLIC_URL").isEmpty()) settings["linkBase"] = dav::collectionAddress(env("PUTGD_TEST_WEBDAV_PUBLIC_URL"));
        Destination d{dav::webdavId, "it-webdav", "r1", settings, {{"mode", "session"}, {"reference", QJsonValue::Null}}};
        credentials_.setSession(d.profileId, {env("PUTGD_TEST_WEBDAV_USER"), secret("PUTGD_TEST_WEBDAV_PASSWORD_FILE"), dav::binding(settings, dav::webdavId)});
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
    UploadResult upload(DavProvider& provider, const Destination& d, const Artifact& a, std::shared_ptr<std::atomic_bool> cancel = {}, std::function<void(const UploadProgress&)> progress = {}) {
        UploadRequest request;
        request.destination = d;
        request.artifact = a;
        request.candidate = a.name;
        request.publicationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        request.condition = "absent";
        request.cancellation = cancel ? cancel : std::make_shared<std::atomic_bool>(false);
        request.progress = std::move(progress);
        request.checkpoint = [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); };
        UploadResult out;
        provider.upload(request, [&](UploadResult r) { out = r; });
        return out;
    }
    ShareResult share(DavProvider& provider, const StorageReceipt& receipt, const QString& action = "create") {
        ShareRequest request{"share-" + run_, action, receipt, {}, {}, std::make_shared<std::atomic_bool>(false)};
        ShareResult out;
        QJsonArray kept;
        provider.share(request, journal(kept), [&](ShareResult r) { out = r; });
        return out;
    }
    DeleteResult remove(DavProvider& provider, const StorageReceipt& receipt) {
        DeleteRequest request{"delete-" + run_, receipt, {}, std::make_shared<std::atomic_bool>(false)};
        DeleteResult out;
        QJsonArray kept;
        provider.remove(request, journal(kept), [&](DeleteResult r) { out = r; });
        return out;
    }
    QJsonObject test(DavProvider& provider, const Destination& d, Error& error) {
        QJsonObject out;
        QJsonArray kept;
        provider.testDestination(d, journal(kept), [&](QJsonObject r, Error e) { out = r; error = e; });
        // No checkpoint keeps a share token: it is a secret in the link's path.
        for (const auto& value : kept) if (QJsonDocument(value.toObject()).toJson().contains("/s/")) qWarning() << "journal kept a share link";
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
};
QTEST_GUILESS_MAIN(DavIntegrationTest)
#include "test_dav.moc"
