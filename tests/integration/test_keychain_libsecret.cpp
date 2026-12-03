#include "secrets/CredentialStore.h"
#include <QTest>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QJsonDocument>
#include <QTemporaryDir>
#include "fixtures/Waits.h"
#include <dlfcn.h>
using namespace putgd;
// A Secret Service session's secret as the protocol carries it: (oayays).
struct SecretValue {
    QDBusObjectPath session;
    QByteArray parameters, value;
    QString contentType;
};
Q_DECLARE_METATYPE(SecretValue)
using SecretMap = QMap<QDBusObjectPath, SecretValue>;
using StringMap = QMap<QString, QString>;
Q_DECLARE_METATYPE(SecretMap)
Q_DECLARE_METATYPE(StringMap)
QDBusArgument& operator<<(QDBusArgument& out, const SecretValue& secret) {
    out.beginStructure();
    out << secret.session << secret.parameters << secret.value << secret.contentType;
    out.endStructure();
    return out;
}
const QDBusArgument& operator>>(const QDBusArgument& in, SecretValue& secret) {
    in.beginStructure();
    in >> secret.session >> secret.parameters >> secret.value >> secret.contentType;
    in.endStructure();
    return in;
}
// The Secret Service behind QtKeychain's libsecret backend, on the test's own bus. It takes
// only plain sessions (libsecret falls back to plain when a service refuses DH) and treats
// its first session like oo7-daemon treats a session whose DH shared secret starts with a
// zero byte (#2305): that session can't hand a secret over and can't store one.
class SecretServiceFixture : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Secret.Service")
public:
    // "refused": the broken session's stores fail, as oo7's do. "garbled": they succeed but keep
    // other bytes, which no store must take as written. "healthy": no session is broken.
    QString storeMode = "refused";
    QString brokenSession;
    QStringList sessions;
    int lookupsOnBroken = 0, storesOnBroken = 0, searches = 0;
    struct Item { StringMap attributes; QByteArray value; };
    QMap<QString, Item> items;
    int next = 0;
    bool broken(const QDBusObjectPath& session) const { return storeMode != "healthy" && session.path() == brokenSession; }
public slots:
    QDBusVariant OpenSession(const QString& algorithm, const QDBusVariant&, QDBusObjectPath& result) {
        if (algorithm != "plain") {
            sendErrorReply("org.freedesktop.DBus.Error.NotSupported", "plain sessions only");
            return {};
        }
        result = QDBusObjectPath("/org/freedesktop/secrets/session/s" + QString::number(sessions.size()));
        sessions.append(result.path());
        if (brokenSession.isEmpty()) brokenSession = result.path();
        return QDBusVariant(QString());
    }
    QList<QDBusObjectPath> SearchItems(const StringMap& attributes, QList<QDBusObjectPath>& locked) {
        locked.clear();
        ++searches;
        QList<QDBusObjectPath> found;
        for (auto it = items.cbegin(); it != items.cend(); ++it) {
            bool match = true;
            for (auto a = attributes.cbegin(); a != attributes.cend(); ++a) match = match && it->attributes.value(a.key()) == a.value();
            if (match) found.append(QDBusObjectPath(it.key()));
        }
        return found;
    }
    SecretMap GetSecrets(const QList<QDBusObjectPath>& paths, const QDBusObjectPath& session) {
        SecretMap secrets;
        if (broken(session)) {
            // What libsecret is left with when it can't decrypt: no secret.
            ++lookupsOnBroken;
            return secrets;
        }
        for (const auto& path : paths)
            if (items.contains(path.path())) secrets.insert(path, {session, {}, items[path.path()].value, "text/plain"});
        return secrets;
    }
};
class CollectionFixture : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Secret.Collection")
public:
    SecretServiceFixture* service = nullptr;
public slots:
    QDBusObjectPath CreateItem(const QVariantMap& properties, const SecretValue& secret, bool replace, QDBusObjectPath& prompt) {
        prompt = QDBusObjectPath("/");
        if (service->broken(secret.session)) {
            ++service->storesOnBroken;
            if (service->storeMode == "refused") {
                sendErrorReply("org.freedesktop.DBus.Error.Failed", "synthetic decryption failure");
                return {};
            }
        }
        StringMap attributes;
        properties.value("org.freedesktop.Secret.Item.Attributes").value<QDBusArgument>() >> attributes;
        QString path;
        for (auto it = service->items.cbegin(); it != service->items.cend() && path.isEmpty(); ++it)
            if (replace && it->attributes == attributes) path = it.key();
        if (path.isEmpty()) path = "/org/freedesktop/secrets/collection/fixture/i" + QString::number(service->next++);
        auto value = secret.value;
        if (service->broken(secret.session)) std::reverse(value.begin(), value.end());
        service->items[path] = {attributes, value};
        return QDBusObjectPath(path);
    }
};
class KeychainLibsecretTest : public QObject {
    Q_OBJECT
    SecretServiceFixture service;
    CollectionFixture collection;
    QTemporaryDir directory;
    const QJsonObject reference{{"mode", "keychain"}, {"reference", "synthetic-reference"}};
    // Starts a case as a new resident would: libsecret opens its next session, the broken one.
    void reset(const QString& mode) {
        void* library = dlopen("libsecret-1.so.0", RTLD_LAZY | RTLD_NOLOAD);
        if (library) {
            reinterpret_cast<void (*)()>(dlsym(library, "secret_service_disconnect"))();
            dlclose(library);
        }
        service.storeMode = mode;
        service.items.clear();
        service.lookupsOnBroken = service.storesOnBroken = service.searches = 0;
        service.brokenSession = "/org/freedesktop/secrets/session/s" + QString::number(service.sessions.size());
    }
    // Puts an entry in the fixture as another program (or an earlier resident) stored it.
    void storedElsewhere(const QByteArray& json) {
        service.items["/org/freedesktop/secrets/collection/fixture/stored"] =
            {{{"user", "synthetic-reference"}, {"server", "putgd"}, {"type", "base64"}, {"xdg:schema", "org.qt.keychain"}}, json.toBase64()};
    }
private slots:
    void initTestCase() {
        qputenv("XDG_CURRENT_DESKTOP", "GNOME");
        qunsetenv("KDE_SESSION_VERSION");
        qputenv("XDG_CONFIG_HOME", directory.path().toUtf8());
        qputenv("XDG_DATA_HOME", directory.path().toUtf8());
        qDBusRegisterMetaType<SecretValue>();
        qDBusRegisterMetaType<SecretMap>();
        qDBusRegisterMetaType<StringMap>();
        collection.service = &service;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject("/org/freedesktop/secrets", &service, QDBusConnection::ExportAllSlots));
        // libsecret stores to the default alias's own path.
        QVERIFY(bus.registerObject("/org/freedesktop/secrets/aliases/default", &collection, QDBusConnection::ExportAllSlots));
        QVERIFY(bus.registerService("org.freedesktop.secrets"));
    }
    // A read the broken session answers with nothing is read again on a new session (#2305).
    void unlockReadsAgainOnAFreshSession() {
        reset("refused");
        storedElsewhere(R"({"accessKey":"synthetic-key","secretKey":"synthetic-secret","sessionToken":""})");
        CredentialStore store;
        bool done = false;
        Error error;
        const auto sessionsBefore = service.sessions.size();
        store.unlock("profile", reference, [&](auto result) { error = result; done = true; });
        PUTGD_TRY_VERIFY(done);
        QVERIFY2(!error, qPrintable(error.code));
        QVERIFY(service.lookupsOnBroken > 0);
        QCOMPARE(service.sessions.size(), sessionsBefore + 2);
        QCOMPARE(store.cached("profile", reference)->secretKey, QString("synthetic-secret"));
    }
    // An entry that really isn't there is reported missing after one more read, not read forever.
    void missingEntryIsReadOnceMore() {
        reset("healthy");
        CredentialStore store;
        bool done = false;
        Error error;
        store.unlock("profile", reference, [&](auto result) { error = result; done = true; });
        PUTGD_TRY_VERIFY(done);
        QCOMPARE(error.code, QString("credential_store_unavailable"));
        QVERIFY(error.details["missing"].toBool());
        // QtKeychain looks an entry up as plain text, then as base64: twice per read, two reads.
        QCOMPARE(service.searches, 4);
    }
    // A store the broken session refuses is written again on a new session, and kept.
    void refusedStoreIsWrittenOnAFreshSession() {
        reset("refused");
        CredentialStore store;
        bool done = false;
        Error error;
        store.save("profile", reference, {"synthetic-key", "synthetic-secret", {}}, [&](auto result) { error = result; done = true; });
        PUTGD_TRY_VERIFY(done);
        QVERIFY2(!error, qPrintable(error.code));
        QCOMPARE(service.storesOnBroken, 1);
        QCOMPARE(service.items.size(), 1);
        const auto stored = QJsonDocument::fromJson(QByteArray::fromBase64(service.items.first().value)).object();
        QCOMPARE(stored["secretKey"].toString(), QString("synthetic-secret"));
        QVERIFY(store.cached("profile", reference));
    }
    // A store that keeps other bytes than it was given never passes as written.
    void garbledStoreIsWrittenAgain() {
        reset("garbled");
        CredentialStore store;
        bool done = false;
        Error error;
        store.save("profile", reference, {"synthetic-key", "synthetic-secret", {}}, [&](auto result) { error = result; done = true; });
        PUTGD_TRY_VERIFY(done);
        QVERIFY2(!error, qPrintable(error.code));
        QCOMPARE(service.storesOnBroken, 1);
        QCOMPARE(service.items.size(), 1);
        const auto stored = QJsonDocument::fromJson(QByteArray::fromBase64(service.items.first().value)).object();
        QCOMPARE(stored["secretKey"].toString(), QString("synthetic-secret"));
    }
};
QTEST_GUILESS_MAIN(KeychainLibsecretTest)
#include "test_keychain_libsecret.moc"
