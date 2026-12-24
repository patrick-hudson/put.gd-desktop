#include "secrets/CredentialStore.h"
#include <QTest>
#include <functional>
#include <utility>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusVirtualObject>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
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
template <typename T> T argument(const QVariant& value) {
    return value.canConvert<QDBusArgument>() ? qdbus_cast<T>(value.value<QDBusArgument>()) : value.value<T>();
}
// The Secret Service behind QtKeychain's libsecret backend, on the test's own bus. It takes
// only plain sessions (libsecret falls back to plain when a service refuses DH) and treats
// its first session like oo7-daemon treats a session whose DH shared secret starts with a
// zero byte (#2305): that session can't hand a secret over, and its stores are refused.
// Each call is decoded by hand: Qt 6.4's slot export doesn't match these signatures.
class SecretServiceFixture : public QDBusVirtualObject {
public:
    // "refused": the first session is broken; "healthy": no session is.
    QString storeMode = "refused";
    // A locked keyring that hides its entries: a search finds none, and the collection says it is locked.
    bool locked = false;
    // GNOME Keyring style: SearchItems returns locked items in the second array instead of hiding them.
    bool gnomeLocked = false;
    // Default collection unlock simulation: "" (unsupported), "accept", "cancel", "prompt-error".
    QString unlockMode;
    // The locked keyring gives an empty value instead, as KDE's wallet does after its password question was cancelled.
    bool emptyWhenLocked = false;
    // What KWallet says itself, beside the Secret Service's "locked".
    bool walletOpen = false;
    // KWallet switched off: its process stays, but it names no wallet.
    bool walletOff = false;
    QString brokenSession;
    QStringList sessions;
    int lookupsOnBroken = 0, storesOnBroken = 0, searches = 0, unlocks = 0, collectionUnlocks = 0, prompts = 0, sessionsClosed = 0;
    QMap<QString, QList<QDBusObjectPath>> pendingPrompts;
    struct Item { StringMap attributes; QByteArray value; };
    QMap<QString, Item> items;
    int next = 0;
    // Runs while a store is in flight, before the item is kept.
    std::function<void()> duringStore;
    bool broken(const QDBusObjectPath& session) const { return storeMode != "healthy" && session.path() == brokenSession; }
    QString introspect(const QString&) const override { return {}; }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        const auto call = message.interface() + "." + message.member();
        const auto args = message.arguments();
        const auto reply = [&](const QVariantList& values) { connection.send(message.createReply(values)); return true; };
        const auto refuse = [&](const QString& name, const QString& text) { connection.send(message.createErrorReply(name, text)); return true; };
        if (call == "org.freedesktop.DBus.Properties.GetAll") return reply({QVariant::fromValue(QVariantMap())});
        if (call == "org.freedesktop.DBus.Properties.Get" && args.value(1).toString() == "Locked") return reply({QVariant::fromValue(QDBusVariant(locked))});
        if (call == "org.kde.KWallet.networkWallet" && walletOff) return refuse("org.freedesktop.DBus.Error.Failed", "switched off");
        if (call == "org.kde.KWallet.networkWallet") return reply({"fixture"});
        if (call == "org.kde.KWallet.isOpen") return reply({walletOpen && args.value(0).toString() == "fixture"});
        if (call == "org.freedesktop.Secret.Service.OpenSession") {
            if (args.value(0).toString() != "plain") return refuse("org.freedesktop.DBus.Error.NotSupported", "plain sessions only");
            const QDBusObjectPath session("/org/freedesktop/secrets/session/s" + QString::number(sessions.size()));
            sessions.append(session.path());
            if (brokenSession.isEmpty()) brokenSession = session.path();
            return reply({QVariant::fromValue(QDBusVariant(QString())), QVariant::fromValue(session)});
        }
        if (call == "org.freedesktop.Secret.Service.ReadAlias" && !unlockMode.isEmpty()) {
            const auto path = args.value(0).toString() == "default" ? QStringLiteral("/org/freedesktop/secrets/collection/fixture") : QStringLiteral("/");
            return reply({QVariant::fromValue(QDBusObjectPath(path))});
        }
        if (call == "org.freedesktop.Secret.Session.Close") {
            ++sessionsClosed;
            return reply({});
        }
        if (call == "org.freedesktop.Secret.Service.Unlock" && !unlockMode.isEmpty()) {
            ++unlocks;
            const auto objects = argument<QList<QDBusObjectPath>>(args.value(0));
            for (const auto& o : objects) if (o.path() == "/org/freedesktop/secrets/collection/fixture") ++collectionUnlocks;
            if (!locked) return reply({QVariant::fromValue(objects), QVariant::fromValue(QDBusObjectPath("/"))});
            const QString promptPath = "/org/freedesktop/secrets/prompt/p" + QString::number(next++);
            pendingPrompts.insert(promptPath, objects);
            return reply({QVariant::fromValue(QList<QDBusObjectPath>()), QVariant::fromValue(QDBusObjectPath(promptPath))});
        }
        if (call == "org.freedesktop.Secret.Prompt.Prompt" && pendingPrompts.contains(message.path())) {
            ++prompts;
            const auto objects = pendingPrompts.take(message.path());
            if (unlockMode == "prompt-error") return refuse("org.freedesktop.Secret.Error.Failed", "CLI prompter not available");
            if (unlockMode == "stale-prompt") return refuse("org.freedesktop.DBus.Error.UnknownObject", "Unknown object");
            if (unlockMode == "slow-prompt" || unlockMode == "prompt-noreply") {
                const auto path = message.path();
                const bool noReply = unlockMode == "prompt-noreply";
                if (noReply) refuse("org.freedesktop.DBus.Error.NoReply", "delayed prompt");
                else reply({});
                QTimer::singleShot(noReply ? 100 : 2200, this, [this, connection, path, objects] {
                    locked = false;
                    auto signal = QDBusMessage::createSignal(path, "org.freedesktop.Secret.Prompt", "Completed");
                    signal.setArguments({false, QVariant::fromValue(QDBusVariant(QVariant::fromValue(objects)))});
                    connection.send(signal);
                });
                return true;
            }
            const bool dismissed = unlockMode == "cancel";
            if (!dismissed) locked = false;
            reply({});
            auto signal = QDBusMessage::createSignal(message.path(), "org.freedesktop.Secret.Prompt", "Completed");
            signal.setArguments({dismissed, QVariant::fromValue(QDBusVariant(QVariant::fromValue(dismissed ? QList<QDBusObjectPath>() : objects)))});
            connection.send(signal);
            return true;
        }
        if (call == "org.freedesktop.Secret.Service.SearchItems") {
            ++searches;
            const auto attributes = argument<StringMap>(args.value(0));
            QList<QDBusObjectPath> found;
            for (auto it = items.cbegin(); it != items.cend(); ++it) {
                bool match = true;
                for (auto a = attributes.cbegin(); a != attributes.cend(); ++a) match = match && it->attributes.value(a.key()) == a.value();
                if (match) found.append(QDBusObjectPath(it.key()));
            }
            if (locked && gnomeLocked) return reply({QVariant::fromValue(QList<QDBusObjectPath>()), QVariant::fromValue(found)});
            if (locked && !emptyWhenLocked) found.clear();
            return reply({QVariant::fromValue(found), QVariant::fromValue(QList<QDBusObjectPath>())});
        }
        if (call == "org.freedesktop.Secret.Service.GetSecrets") {
            const auto session = argument<QDBusObjectPath>(args.value(1));
            SecretMap secrets;
            // What libsecret is left with when it can't decrypt: no secret.
            if (broken(session)) ++lookupsOnBroken;
            else
                for (const auto& path : argument<QList<QDBusObjectPath>>(args.value(0)))
                    if (items.contains(path.path())) secrets.insert(path, {session, {}, locked ? QByteArray() : items[path.path()].value, "text/plain"});
            return reply({QVariant::fromValue(secrets)});
        }
        if (call == "org.freedesktop.Secret.Collection.CreateItem") {
            const auto secret = argument<SecretValue>(args.value(1));
            if (broken(secret.session)) {
                ++storesOnBroken;
                return refuse("org.freedesktop.DBus.Error.Failed", "synthetic decryption failure");
            }
            if (duringStore) std::exchange(duringStore, {})();
            // KDE's wallet says so too when its password question was cancelled, and keeps nothing.
            if (locked) return reply({QVariant::fromValue(QDBusObjectPath("/org/freedesktop/secrets/collection/fixture/none")), QVariant::fromValue(QDBusObjectPath("/"))});
            const auto attributes = argument<StringMap>(argument<QVariantMap>(args.value(0)).value("org.freedesktop.Secret.Item.Attributes"));
            QString path;
            for (auto it = items.cbegin(); it != items.cend() && path.isEmpty(); ++it)
                if (args.value(2).toBool() && it->attributes == attributes) path = it.key();
            if (path.isEmpty()) path = "/org/freedesktop/secrets/collection/fixture/i" + QString::number(next++);
            items[path] = {attributes, secret.value};
            return reply({QVariant::fromValue(QDBusObjectPath(path)), QVariant::fromValue(QDBusObjectPath("/"))});
        }
        // A clear deletes each item it finds. KDE's wallet forgets how a login is stored when it is locked and its
        // password question is cancelled.
        if (call == "org.freedesktop.Secret.Item.Delete" && locked && items.contains(message.path())) {
            items[message.path()].attributes = {{"user", "synthetic-reference"}, {"server", "putgd"}, {"type", "plaintext"}};
            return refuse("org.freedesktop.Secret.Error.IsLocked", "locked");
        }
        if (call == "org.freedesktop.Secret.Item.Delete" && items.remove(message.path())) return reply({QVariant::fromValue(QDBusObjectPath("/"))});
        return false;
    }
};
class KeychainLibsecretTest : public QObject {
    Q_OBJECT
    SecretServiceFixture service;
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
        service.gnomeLocked = false;
        service.unlockMode.clear();
        service.pendingPrompts.clear();
        service.lookupsOnBroken = service.storesOnBroken = service.searches = service.unlocks = service.collectionUnlocks = service.prompts = service.sessionsClosed = 0;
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
        auto bus = QDBusConnection::sessionBus();
        // The service, the default alias (libsecret stores to its path) and every item.
        QVERIFY(bus.registerVirtualObject("/org/freedesktop/secrets", &service, QDBusConnection::SubPath));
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
        QCOMPARE(service.unlocks, 0);
    }
    // #3969: oo7-daemon hides items while locked (empty SearchItems). Unlock asks the service to
    // unlock the default collection via Prompt, then reads the entry once more.
    void oo7LockedUnlocksDefaultCollectionAndCancelRecovers() {
        reset("healthy");
        storedElsewhere(R"({"accessKey":"synthetic-key","secretKey":"synthetic-secret","sessionToken":""})");
        const auto restore = qScopeGuard([this] { service.locked = service.gnomeLocked = false; service.unlockMode.clear(); });
        CredentialStore store;
        bool done = false;
        Error error;
        const auto run = [&] {
            done = false;
            error = {};
            store.unlock("profile", reference, [&](Error e) { error = e; done = true; });
            PUTGD_TRY_VERIFY(done);
        };
        // 1) Quiet startup read for an unsaved destination must not prompt while locked.
        service.locked = true;
        service.unlockMode = "accept";
        store.setAllowCollectionUnlock(false);
        run();
        QCOMPARE(service.unlocks, 0);
        QCOMPARE(service.prompts, 0);
        QCOMPARE(store.notLoaded("profile", reference).value("reason").toString(), QString("unlock_required"));
        store.setAllowCollectionUnlock(true);
        // 2) Cancel in the desktop password window reports locked, does not hang, and keeps Unlock usable.
        service.unlockMode = "cancel";
        run();
        QCOMPARE(error.code, QString("credential_access_denied"));
        QVERIFY(error.details["locked"].toBool());
        QCOMPARE(service.collectionUnlocks, 1);
        QCOMPARE(service.prompts, 1);
        QVERIFY(service.sessionsClosed >= 1);
        QCOMPARE(store.notLoaded("profile", reference).value("reason").toString(), QString("unlock_required"));
        // 3) Prompt error (e.g. missing/broken prompter) falls back to the old message without hanging.
        service.unlockMode = "prompt-error";
        run();
        QCOMPARE(error.code, QString("credential_store_unavailable"));
        QVERIFY(error.details["missing"].toBool());
        QCOMPARE(store.notLoaded("profile", reference).value("reason").toString(), QString("unlock_required"));
        // 3b) Stale prompt object after Cancel (oo7 0.7.3 UnknownObject) reports locked without hanging.
        service.unlockMode = "stale-prompt";
        run();
        QCOMPARE(error.code, QString("credential_access_denied"));
        QVERIFY(error.details["locked"].toBool());
        QCOMPARE(store.notLoaded("profile", reference).value("reason").toString(), QString("unlock_required"));
        // 4) Pressing Unlock again with a slow Prompt reply still waits for Completed and loads credentials.
        service.unlockMode = "slow-prompt";
        run();
        QVERIFY2(!error, qPrintable(error.code));
        QCOMPARE(service.collectionUnlocks, 4);
        QCOMPARE(store.cached("profile", reference)->secretKey, QString("synthetic-secret"));
        QCOMPARE(store.notLoaded("profile", reference), QJsonObject());
        // 4b) Prompt returning NoReply still waits for Completed instead of giving up on the open window.
        store.forget("profile", reference);
        service.locked = true;
        service.unlockMode = "prompt-noreply";
        run();
        QVERIFY2(!error, qPrintable(error.code));
        QCOMPARE(store.cached("profile", reference)->secretKey, QString("synthetic-secret"));
        // 4c) Concurrent unlocks of two different entries share one prompt and both load credentials.
        const QJsonObject reference2{{"mode", "keychain"}, {"reference", "synthetic-reference-2"}};
        service.items["/org/freedesktop/secrets/collection/fixture/stored2"] =
            {{{"user", "synthetic-reference-2"}, {"server", "putgd"}, {"type", "base64"}, {"xdg:schema", "org.qt.keychain"}},
             QByteArray(R"({"accessKey":"synthetic-key-2","secretKey":"synthetic-secret-2","sessionToken":""})").toBase64()};
        store.forget("profile", reference);
        service.locked = true;
        service.unlockMode = "slow-prompt";
        const int promptsBefore = service.prompts;
        bool done1 = false, done2 = false;
        Error err1, err2;
        store.unlock("profile", reference, [&](Error e) { err1 = e; done1 = true; });
        store.unlock("profile2", reference2, [&](Error e) { err2 = e; done2 = true; });
        PUTGD_TRY_VERIFY(done1 && done2);
        QVERIFY2(!err1, qPrintable(err1.code));
        QVERIFY2(!err2, qPrintable(err2.code));
        QCOMPARE(service.prompts, promptsBefore + 1);
        QCOMPARE(store.cached("profile", reference)->secretKey, QString("synthetic-secret"));
        QCOMPARE(store.cached("profile2", reference2)->secretKey, QString("synthetic-secret-2"));
        // 5) Unlocked keyring still loads even when collection unlock is disabled.
        store.forget("profile", reference);
        store.setAllowCollectionUnlock(false);
        run();
        store.setAllowCollectionUnlock(true);
        QVERIFY2(!error, qPrintable(error.code));
        QCOMPARE(store.cached("profile", reference)->secretKey, QString("synthetic-secret"));
    }
    // #3969: GNOME Keyring lists locked matches in SearchItems so libsecret prompts once itself;
    // Cancel must not trigger a second collection Unlock prompt.
    void gnomeKeyringLockedBehavesAsBefore() {
        reset("healthy");
        storedElsewhere(R"({"accessKey":"synthetic-key","secretKey":"synthetic-secret","sessionToken":""})");
        const auto restore = qScopeGuard([this] { service.locked = service.gnomeLocked = false; service.unlockMode.clear(); });
        service.locked = true;
        service.gnomeLocked = true;
        service.unlockMode = "cancel";
        CredentialStore store;
        bool done = false;
        Error error;
        store.unlock("profile", reference, [&](Error e) { error = e; done = true; });
        PUTGD_TRY_VERIFY(done);
        QVERIFY(error);
        QCOMPARE(service.collectionUnlocks, 0);
        QCOMPARE(service.prompts, 1);
        QCOMPARE(store.notLoaded("profile", reference).value("reason").toString(), QString("unlock_required"));
        service.unlockMode = "accept";
        done = false;
        error = {};
        store.unlock("profile", reference, [&](Error e) { error = e; done = true; });
        PUTGD_TRY_VERIFY(done);
        QVERIFY2(!error, qPrintable(error.code));
        QCOMPARE(service.collectionUnlocks, 0);
        QCOMPARE(service.prompts, 2);
        QCOMPARE(store.cached("profile", reference)->secretKey, QString("synthetic-secret"));
    }
    // #3058: saved credentials that aren't loaded have to be unlocked, also after a locked keyring hid them
    // from a read. Only an unlocked keyring without the entry, or a sign-out, means entering them again.
    void lockedCredentialsAreNotMissing() {
        reset("healthy");
        storedElsewhere(R"({"accessKey":"synthetic-key","secretKey":"synthetic-secret","sessionToken":""})");
        const auto restore = qScopeGuard([this] { service.locked = service.emptyWhenLocked = false; });
        const QJsonObject locked{{"reason", "unlock_required"}};
        CredentialStore store;
        bool done = false;
        Error error;
        const auto ended = [&](Error result) { error = result; done = true; };
        const auto unlock = [&](bool works) {
            done = false;
            store.unlock("profile", reference, ended);
            PUTGD_TRY_VERIFY(done);
            QCOMPARE(!error, works);
        };
        const auto erase = [&] {
            done = false;
            store.erase("profile", reference, ended);
            PUTGD_TRY_VERIFY(done);
        };
        QCOMPARE(store.notLoaded("profile", reference), locked);
        QCOMPARE(store.notLoaded("profile", QJsonObject{{"mode", "session"}, {"reference", QJsonValue::Null}}), QJsonObject());
        service.locked = true;
        const int before = service.searches;
        unlock(false);
        // One read, so one password question (#3081): QtKeychain looks an entry up twice per read.
        QCOMPARE(service.searches, before + 2);
        QCOMPARE(store.notLoaded("profile", reference), locked);
        service.emptyWhenLocked = true;
        unlock(false);
        QCOMPARE(error.code, QString("credential_access_denied"));
        QCOMPARE(store.notLoaded("profile", reference), locked);
        service.emptyWhenLocked = false;
        // A sign-out that the locked keyring didn't carry out: the entry is still there, and it says so (#3080).
        erase();
        QCOMPARE(service.items.size(), 1);
        QCOMPARE(error.code, QString("credential_access_denied"));
        // The same on KDE, whose wallet shows the entry and loses its labels if a deletion is cancelled.
        service.emptyWhenLocked = true;
        erase();
        service.emptyWhenLocked = false;
        QCOMPARE(service.items.size(), 1);
        QCOMPARE(error.code, QString("credential_access_denied"));
        QCOMPARE(store.notLoaded("profile", reference), locked);
        service.locked = false;
        unlock(true);
        QCOMPARE(store.notLoaded("profile", reference), QJsonObject());
        store.forget("profile", reference);
        QCOMPARE(store.notLoaded("profile", reference), locked);
        erase();
        QVERIFY(!error);
        QVERIFY(service.items.isEmpty());
        QCOMPARE(store.notLoaded("profile", reference), QJsonObject());
        // Already gone, so there is nothing a locked keyring could keep.
        service.locked = true;
        erase();
        QVERIFY(!error);
        service.locked = false;
        // Entered again while it is locked: the keyring didn't keep it, and put.gd says so (#3123).
        service.locked = true;
        done = false;
        store.save("profile", reference, {"synthetic-key", "synthetic-secret", {}}, ended);
        PUTGD_TRY_VERIFY(done);
        QCOMPARE(error.code, QString("credential_access_denied"));
        QVERIFY(!store.cached("profile", reference));
        service.locked = false;
        // Entered again, it is there again.
        done = false;
        store.save("profile", reference, {"synthetic-key", "synthetic-secret", {}}, ended);
        PUTGD_TRY_VERIFY(done);
        // The same for a login that is loaded and renewed: the one that was kept stays in use.
        service.locked = true;
        done = false;
        store.updateIfGeneration("profile", reference, store.cached("profile", reference)->generation, {"synthetic-key", "renewed", {}},
                                 [&](Error result, quint64) { ended(result); });
        PUTGD_TRY_VERIFY(done);
        QCOMPARE(error.code, QString("credential_access_denied"));
        QCOMPARE(store.cached("profile", reference)->secretKey, QString("synthetic-secret"));
        service.locked = false;
        store.forget("profile", reference);
        QCOMPARE(store.notLoaded("profile", reference), locked);
        service.items.clear();
        unlock(false);
        QCOMPARE(store.notLoaded("profile", reference), QJsonObject());
        // A read that a locked keyring refused says nothing new about it.
        service.locked = true;
        unlock(false);
        QCOMPARE(store.notLoaded("profile", reference), QJsonObject());
    }
    // Debian 13's KWallet serves the Secret Service itself and calls an open wallet locked there, so the wallet is
    // asked too. A newer KWallet is another process, and may call a locked wallet open: it doesn't count. On KDE
    // that process answers for KWallet under its own name while another keyring, a locked one, has the common name.
    // An older KWallet beside such a keyring answers itself, unless it is switched off.
    void openWalletWithoutTheLoginIsNotLocked_data() {
        QTest::addColumn<bool>("sameProcess");
        QTest::addColumn<bool>("walletOpen");
        QTest::addColumn<bool>("kde");
        QTest::addColumn<bool>("ownName");
        QTest::addColumn<bool>("off");
        QTest::addColumn<bool>("commonLocked");
        QTest::addColumn<bool>("locked");
        QTest::newRow("one process, open") << true << true << false << false << false << true << false;
        QTest::newRow("one process, closed") << true << false << false << false << false << true << true;
        QTest::newRow("two processes") << false << true << false << false << false << true << true;
        QTest::newRow("beside another keyring") << false << true << true << true << false << true << false;
        QTest::newRow("older, open beside a locked keyring") << false << true << true << false << false << true << false;
        QTest::newRow("older, closed beside an open keyring") << false << false << true << false << false << false << true;
        QTest::newRow("switched off beside an open keyring") << false << false << true << false << true << false << false;
    }
    void openWalletWithoutTheLoginIsNotLocked() {
        QFETCH(bool, sameProcess);
        QFETCH(bool, walletOpen);
        QFETCH(bool, kde);
        QFETCH(bool, ownName);
        QFETCH(bool, off);
        QFETCH(bool, commonLocked);
        QFETCH(bool, locked);
        reset("healthy");
        // The other process is another connection, whose wallet answers on a thread of its own.
        SecretServiceFixture other;
        QThread thread;
        auto wallet = sameProcess ? QDBusConnection::sessionBus() : QDBusConnection::connectToBus(QDBusConnection::SessionBus, "wallet");
        const auto restore = qScopeGuard([&] {
            qputenv("XDG_CURRENT_DESKTOP", "GNOME");
            wallet.unregisterService("org.kde.secretservicecompat");
            wallet.unregisterService("org.kde.kwalletd6");
            wallet.unregisterObject("/modules/kwalletd6");
            QDBusConnection::disconnectFromBus("wallet");
            thread.quit();
            thread.wait();
            service.locked = service.walletOpen = false;
        });
        // Before the move: Qt makes a helper for a registered object, and an object in another thread can't own it.
        QVERIFY(wallet.registerVirtualObject("/modules/kwalletd6", sameProcess ? &service : &other));
        if (ownName) QVERIFY(wallet.registerVirtualObject("/org/freedesktop/secrets", &other, QDBusConnection::SubPath));
        if (!sameProcess) {
            other.moveToThread(&thread);
            thread.start();
        }
        QVERIFY(wallet.registerService("org.kde.kwalletd6"));
        if (ownName) QVERIFY(wallet.registerService("org.kde.secretservicecompat"));
        if (kde) qputenv("XDG_CURRENT_DESKTOP", "KDE");
        service.locked = commonLocked;
        service.walletOpen = other.walletOpen = walletOpen;
        other.walletOff = off;
        CredentialStore store;
        bool done = false;
        store.unlock("profile", reference, [&](auto) { done = true; });
        PUTGD_TRY_VERIFY(done);
        QCOMPARE(store.notLoaded("profile", reference).value("reason").toString(), QString(locked ? "unlock_required" : ""));
    }
    // An open keyring whose entry can't be used: it has to be entered again.
    void unusableLoginIsNotLocked() {
        reset("healthy");
        storedElsewhere("{}");
        CredentialStore store;
        bool done = false;
        Error error;
        store.unlock("profile", reference, [&](auto result) { error = result; done = true; });
        PUTGD_TRY_VERIFY(done);
        QCOMPARE(error.code, QString("credential_invalid"));
        QCOMPARE(store.notLoaded("profile", reference), QJsonObject());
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
    // A sign-out that erased the entry while a refused store was in flight is not undone by
    // writing the store again.
    void eraseDuringARefusedStoreIsNotUndone() {
        reset("refused");
        CredentialStore store;
        bool saved = false, erased = false;
        Error saveError, eraseError;
        store.save("profile", reference, {"synthetic-key", "synthetic-secret", {}}, [&](auto result) { saveError = result; saved = true; });
        store.erase("profile", reference, [&](auto result) { eraseError = result; erased = true; });
        PUTGD_TRY_VERIFY(saved && erased);
        QCOMPARE(saveError.code, QString("credential_setup_required"));
        QVERIFY2(!eraseError, qPrintable(eraseError.code));
        QCOMPARE(service.storesOnBroken, 1);
        QVERIFY(service.items.isEmpty());
        QVERIFY(!store.cached("profile", reference));
    }
    // A sign-out while a store is in flight leaves nothing in the cache or the keychain.
    void eraseDuringAStoreIsNotUndone() {
        reset("healthy");
        CredentialStore store;
        bool saved = false, erased = false;
        Error saveError, eraseError;
        service.duringStore = [&] { store.erase("profile", reference, [&](auto result) { eraseError = result; erased = true; }); };
        store.save("profile", reference, {"synthetic-key", "synthetic-secret", {}}, [&](auto result) { saveError = result; saved = true; });
        PUTGD_TRY_VERIFY(saved && erased);
        QCOMPARE(saveError.code, QString("credential_setup_required"));
        QVERIFY2(!eraseError, qPrintable(eraseError.code));
        QVERIFY(service.items.isEmpty());
        QVERIFY(!store.cached("profile", reference));
    }
    // #2349 Item 9: updateIfGeneration distinguishes a pre-write stale rejection
    // (durableWriteCommitted=false) from a stale cache commit after the durable keychain
    // write already succeeded (durableWriteCommitted=true, with eraseQueued distinguishing
    // cache-only invalidation from a queued erase).
    void updateIfGenerationDistinguishesPreAndPostWriteStale() {
        reset("healthy");
        CredentialStore store;
        bool initDone = false;
        Error initErr;
        store.save("profile", reference, {"key-1", "secret-1", {}}, [&](Error e) { initErr = e; initDone = true; });
        PUTGD_TRY_VERIFY(initDone);
        QVERIFY2(!initErr, qPrintable(initErr.code));
        const auto gen1 = store.cached("profile", reference)->generation;

        // 1) Pre-write stale generation: keychain untouched, durableWriteCommitted == false.
        bool preDone = false;
        Error preErr;
        quint64 preGen = 99;
        store.updateIfGeneration("profile", reference, gen1 + 100, {"key-bad", "secret-bad", {}},
                                 [&](Error e, quint64 g) { preErr = e; preGen = g; preDone = true; });
        PUTGD_TRY_VERIFY(preDone);
        QCOMPARE(preErr.code, QString("credential_stale"));
        QCOMPARE(preGen, quint64(0));
        QCOMPARE(preErr.details["durableWriteCommitted"].toBool(), false);
        QCOMPARE(QJsonDocument::fromJson(QByteArray::fromBase64(service.items.first().value)).object()["secretKey"].toString(),
                 QString("secret-1"));

        // 2) Cache invalidation (forget) while WritePasswordJob is in flight:
        //    durable keychain write already succeeded (durableWriteCommitted == true, eraseQueued == false).
        bool forgetDone = false;
        Error forgetErr;
        quint64 forgetGen = 99;
        service.duringStore = [&] { store.forget("profile", reference); };
        store.updateIfGeneration("profile", reference, gen1, {"key-2", "secret-2", {}},
                                 [&](Error e, quint64 g) { forgetErr = e; forgetGen = g; forgetDone = true; });
        PUTGD_TRY_VERIFY(forgetDone);
        QCOMPARE(forgetErr.code, QString("credential_stale"));
        QCOMPARE(forgetGen, quint64(0));
        QCOMPARE(forgetErr.details["durableWriteCommitted"].toBool(), true);
        QCOMPARE(forgetErr.details["eraseQueued"].toBool(), false);
        QVERIFY(!store.cached("profile", reference).has_value());
        QCOMPARE(QJsonDocument::fromJson(QByteArray::fromBase64(service.items.first().value)).object()["secretKey"].toString(),
                 QString("secret-2"));

        // Re-unlock so we have a fresh generation for the erase-in-flight check.
        bool unlocked = false;
        Error unlockErr;
        store.unlock("profile", reference, [&](Error e) { unlockErr = e; unlocked = true; });
        PUTGD_TRY_VERIFY(unlocked);
        QVERIFY2(!unlockErr, qPrintable(unlockErr.code));
        const auto gen2 = store.cached("profile", reference)->generation;

        // 3) erase() while WritePasswordJob is in flight:
        //    durableWriteCommitted == true, eraseQueued == true, and queued DeletePasswordJob clears keychain.
        bool updateDone = false, eraseDone = false;
        Error updateErr, eraseErr;
        quint64 updateGen = 99;
        service.duringStore = [&] {
            store.erase("profile", reference, [&](Error e) { eraseErr = e; eraseDone = true; });
        };
        store.updateIfGeneration("profile", reference, gen2, {"key-3", "secret-3", {}},
                                 [&](Error e, quint64 g) { updateErr = e; updateGen = g; updateDone = true; });
        PUTGD_TRY_VERIFY(updateDone && eraseDone);
        QCOMPARE(updateErr.code, QString("credential_stale"));
        QCOMPARE(updateGen, quint64(0));
        QCOMPARE(updateErr.details["durableWriteCommitted"].toBool(), true);
        QCOMPARE(updateErr.details["eraseQueued"].toBool(), true);
        QVERIFY2(!eraseErr, qPrintable(eraseErr.code));
        QVERIFY(service.items.isEmpty());
        QVERIFY(!store.cached("profile", reference).has_value());
    }
};
QTEST_GUILESS_MAIN(KeychainLibsecretTest)
#include "test_keychain_libsecret.moc"
