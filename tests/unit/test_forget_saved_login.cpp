// #3090: removing a destination deletes its login from the keychain, and only that one. The keychain is a fake here;
// nothing reaches the OS store.
#include "app/SetupService.h"
#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include "storage/proton/ProtonProvider.h"
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>
using namespace putgd;
namespace {
struct FakeKeychain final : CredentialStore {
    QStringList deleted;
    Error refusal;
    QStringList asked; // the entries an unlock read
    QList<bool> allowedPrompt;
    bool locked = false;
    bool unlockOnFirst = false;
    bool keychainLocked() const override { return locked; }
    void unlock(const QString&, const QJsonObject& reference, std::function<void(Error)> reply) override {
        asked.append(reference["reference"].toString());
        allowedPrompt.append(collectionUnlockAllowed());
        if (locked && unlockOnFirst) { locked = false; reply({}); return; }
        reply(locked ? Error{"credential_store_unavailable", "synthetic", {}} : Error{});
    }
    void save(const QString&, const QJsonObject&, Credentials, std::function<void(Error)> reply) override { reply({}); }
    void eraseEntry(const QString&, const QJsonObject& reference, std::function<void(Error)> reply) override {
        if (!refusal) deleted.append(reference["reference"].toString());
        reply(refusal);
    }
};
const QString login = "putgd/first";
QJsonObject keychain(const QString& reference) { return {{"mode", "keychain"}, {"reference", reference}}; }
struct Rig {
    QTemporaryDir dir;
    SettingsService settings{dir.filePath("config.json"), [](auto, auto) { return Error{}; }};
    FakeKeychain store;
    DestinationStatus status{dir.filePath("destination-status.json"), settings};
    SetupService setup{settings, store, {}};
    Rig() { setup.setDestinationStatus(&status); }
    void use(const QStringList& ids, const QJsonObject& encrypt = {}, bool shared = true) {
        auto document = test::configuration(dir.path(), true);
        const auto model = test::configuration(dir.path())["profiles"].toArray().first().toObject();
        QJsonArray profiles;
        for (const auto& id : ids) {
            auto profile = model;
            profile["id"] = id;
            profile["label"] = "Synthetic " + id;
            profile["credentials"] = keychain(shared ? login : "putgd/" + id);
            if (!encrypt.isEmpty()) profile["encrypt"] = encrypt;
            profiles.append(profile);
        }
        document["profiles"] = profiles;
        const auto saved = settings.save(document, settings.revision());
        if (!saved) qFatal("synthetic configuration refused: %s", qPrintable(saved.error.message));
    }
    QJsonObject run(const QString& kind, const QString& id, const QJsonObject& input = {}) {
        QString job;
        QJsonObject state;
        setup.start(kind, id, settings.revision(), input, [&](Error e, QJsonObject result) { if (e) qFatal("%s", qPrintable(e.message)); job = result["setupId"].toString(); });
        const auto ended = [&] { setup.inspect(job, [&](Error, QJsonObject value) { state = value; }); return state["state"] != "running"; };
        if (!test::waitFor(ended, 5000)) qFatal("the step never ended");
        return state;
    }
    void storeLogin(const QString& id) { run("storeCredentials", id, {{"accessKey", "synthetic"}, {"secretKey", "synthetic"}, {"sessionToken", ""}}); }
};
}
class ForgetSavedLogin : public QObject {
    Q_OBJECT
private slots:
    void theLastDestinationTakesTheLoginWithIt_data() {
        QTest::addColumn<QString>("removedFirst");
        QTest::newRow("the one that stored it goes first") << "first";
        QTest::newRow("the other one goes first") << "second";
    }
    void theLastDestinationTakesTheLoginWithIt() {
        QFETCH(QString, removedFirst);
        const auto other = removedFirst == "first" ? QString("second") : QString("first");
        Rig rig;
        rig.use({"first", "second"});
        rig.storeLogin("first");
        QCOMPARE(rig.run("forgetCredentials", removedFirst)["result"].toObject()["kept"].toString(), QString("shared"));
        QVERIFY(rig.store.deleted.isEmpty());
        rig.use({other});
        QVERIFY(rig.run("forgetCredentials", other)["result"].toObject()["deleted"].toBool());
        QCOMPARE(rig.store.deleted, QStringList{login});
    }
    // #3136: GNOME asks for the keychain's password at each read. After Cancel put.gd asks no more by itself;
    // Unlock saved credentials still does. An open keychain is read for every destination.
    void cancelAtStartCountsForEveryDestination_data() {
        QTest::addColumn<bool>("locked");
        QTest::newRow("cancelled") << true;
        QTest::newRow("open") << false;
    }
    void cancelAtStartCountsForEveryDestination() {
        QFETCH(bool, locked);
        Rig rig;
        rig.store.locked = locked;
        rig.setup.setNamedCredentials([](const QJsonObject&, const QMap<QString, QString>&, QStringList* names) { names->append("token"); return Error{}; });
        rig.use({"first", "second", "third"}, {}, false);
        rig.setup.unlockSavedCredentials();
        QVERIFY(!rig.setup.savedCredentialsSettled());
        QCOMPARE(rig.store.asked.size(), 1);
        PUTGD_TRY_VERIFY(rig.setup.savedCredentialsSettled());
        rig.store.asked.sort();
        if (locked) QCOMPARE(rig.store.asked.size(), 1);
        else QCOMPARE(rig.store.asked, QStringList({"putgd/first", "putgd/second", "putgd/third"}));
        rig.store.asked.clear();
        rig.run("unlockCredentials", "third");
        QCOMPARE(rig.store.asked, QStringList{"putgd/third"});
    }
    // #3969: at startup, only destinations put.gd saved keys for may trigger the oo7 collection unlock;
    // unsaved ones are still read quietly, and the explicit Unlock button always allows prompting.
    void startupOnlyAllowsCollectionUnlockForSavedDestinations() {
        Rig rig;
        rig.store.locked = true;
        rig.setup.setNamedCredentials([](const QJsonObject&, const QMap<QString, QString>&, QStringList* names) { names->append("token"); return Error{}; });
        rig.use({"unsaved", "saved"}, {}, false);
        // Only unsaved destination configured: startup reads it quietly without collection unlock.
        rig.setup.unlockSavedCredentials();
        PUTGD_TRY_VERIFY(rig.setup.savedCredentialsSettled());
        QCOMPARE(rig.store.asked.size(), 1);
        QCOMPARE(rig.store.allowedPrompt, QList<bool>{false});
        // Explicit Unlock button always allows collection unlock.
        rig.store.asked.clear();
        rig.store.allowedPrompt.clear();
        rig.run("unlockCredentials", "unsaved");
        QCOMPARE(rig.store.allowedPrompt, QList<bool>{true});
        // With two saved destinations and a locked keyring, Cancel at start asks only once;
        // once the first unlock opens the keyring, both destinations load without prompting again.
        Rig rig2;
        rig2.store.locked = true;
        rig2.setup.setNamedCredentials([](const QJsonObject&, const QMap<QString, QString>&, QStringList* names) { names->append("token"); return Error{}; });
        rig2.use({"unsaved", "saved-a", "saved-b"}, {}, false);
        rig2.status.keychainWritten("putgd/saved-a");
        rig2.status.keychainWritten("putgd/saved-b");
        rig2.setup.unlockSavedCredentials();
        PUTGD_TRY_VERIFY(rig2.setup.savedCredentialsSettled());
        QCOMPARE(rig2.store.asked.size(), 1);
        QVERIFY(rig2.store.asked.first() == "putgd/saved-a" || rig2.store.asked.first() == "putgd/saved-b");
        QCOMPARE(rig2.store.allowedPrompt, QList<bool>{true});
        // Once the first startup unlock opens the keyring, the second saved destination loads too.
        Rig rig3;
        rig3.store.locked = true;
        rig3.store.unlockOnFirst = true;
        rig3.setup.setNamedCredentials([](const QJsonObject&, const QMap<QString, QString>&, QStringList* names) { names->append("token"); return Error{}; });
        rig3.use({"unsaved", "saved-a", "saved-b"}, {}, false);
        rig3.status.keychainWritten("putgd/saved-a");
        rig3.status.keychainWritten("putgd/saved-b");
        rig3.setup.unlockSavedCredentials();
        PUTGD_TRY_VERIFY(rig3.setup.savedCredentialsSettled());
        QVERIFY(rig3.store.asked.contains("putgd/saved-a"));
        QVERIFY(rig3.store.asked.contains("putgd/saved-b"));
        QCOMPARE(rig3.store.allowedPrompt.first(), true);
        // S1: an encrypted-links passphrase (allowed to prompt) runs before an unsaved destination's quiet read.
        Rig rig4;
        rig4.store.locked = true;
        rig4.setup.setNamedCredentials([](const QJsonObject&, const QMap<QString, QString>&, QStringList* names) { names->append("token"); return Error{}; });
        rig4.use({"unsaved"}, {{"mode", "passphrase"}, {"passphraseCredentials", keychain("putgd/passphrase")}}, false);
        rig4.setup.unlockSavedCredentials();
        PUTGD_TRY_VERIFY(rig4.setup.savedCredentialsSettled());
        QCOMPARE(rig4.store.asked, QStringList{"putgd/passphrase"});
        QCOMPARE(rig4.store.allowedPrompt, QList<bool>{true});
    }
    // Older encrypted links need their passphrase, so only the login goes.
    void anEncryptedLinksPassphraseStays() {
        Rig rig;
        rig.use({"first"}, {{"mode", "off"}, {"passphraseCredentials", keychain("putgd/passphrase")}});
        rig.storeLogin("first");
        QVERIFY(rig.run("forgetCredentials", "first")["result"].toObject()["deleted"].toBool());
        QCOMPARE(rig.store.deleted, QStringList{login});
    }
    void anEntryPutgdDidNotSaveStays() {
        Rig rig;
        rig.use({"first"});
        QCOMPARE(rig.run("forgetCredentials", "first")["result"].toObject()["kept"].toString(), QString("not_saved_by_putgd"));
        QVERIFY(rig.store.deleted.isEmpty());
    }
    // #3151: Proton's helper keeps the login, so it deletes it, with the link password unless another destination has it.
    void aProtonLoginIsDeletedByItsHelper_data() {
        QTest::addColumn<QString>("password");
        QTest::addColumn<QString>("othersPassword");
        QTest::addColumn<QString>("deletedPassword");
        const QString own = "putgd/proton/link/first", others = "putgd/proton/link/second";
        QTest::newRow("own link password") << own << others << own;
        QTest::newRow("shared link password") << own << own << QString();
        QTest::newRow("named like another login") << "putgd/proton/second" << others << QString();
        QTest::newRow("named like its own login") << "putgd/proton/first" << others << QString();
    }
    void aProtonLoginIsDeletedByItsHelper() {
        QFETCH(QString, password);
        QFETCH(QString, othersPassword);
        QFETCH(QString, deletedPassword);
        Rig rig;
        auto document = test::configuration(rig.dir.path(), true);
        QJsonArray profiles;
        for (const QString id : {"first", "second"}) {
            auto settings = ProtonProvider::defaults();
            settings["sharePasswordReference"] = id == "first" ? password : othersPassword;
            profiles.append(QJsonObject{{"id", id}, {"label", "Synthetic " + id}, {"provider", "proton-drive"}, {"settings", settings}, {"credentials", keychain("putgd/proton/" + id)}});
        }
        document["profiles"] = profiles;
        const auto saved = rig.settings.save(document, rig.settings.revision());
        QVERIFY2(saved, qPrintable(saved.error.message));
        QList<QJsonObject> asked;
        rig.setup.setProviderSetup([&](const QString& kind, const Destination& destination, const QJsonObject& input, JsonReply reply, auto) {
            if (kind == "forgetCredentials") asked.append({{"login", destination.credentialReference["reference"]}, {"input", input}});
            reply({}, {{"deleted", true}, {"revoked", false}});
        });
        QCOMPARE(rig.run("forgetCredentials", "first")["result"].toObject()["kept"].toString(), QString("not_saved_by_putgd"));
        QVERIFY(asked.isEmpty());
        rig.run("connectAccount", "first");
        const auto result = rig.run("forgetCredentials", "first")["result"].toObject();
        QVERIFY(result["deleted"].toBool() && !result["revoked"].toBool(true));
        QCOMPARE(asked.size(), 1);
        QCOMPARE(asked[0]["login"].toString(), QString("putgd/proton/first"));
        QCOMPARE(asked[0]["input"].toObject()["passwordReference"].toString(), deletedPassword);
        QVERIFY(rig.store.deleted.isEmpty() && !rig.status.keychainSaved("putgd/proton/first"));
    }
    void aLockedKeychainSaysSoAndCanBeTriedAgain() {
        Rig rig;
        rig.use({"first"});
        rig.storeLogin("first");
        rig.store.refusal = {"credential_access_denied", "Synthetic lock", {{"locked", true}}};
        const auto job = rig.run("forgetCredentials", "first");
        QCOMPARE(job["state"].toString(), QString("failed"));
        QVERIFY(job["error"].toObject()["details"].toObject()["locked"].toBool());
        rig.store.refusal = {};
        QVERIFY(rig.run("forgetCredentials", "first")["result"].toObject()["deleted"].toBool());
    }
};
QTEST_GUILESS_MAIN(ForgetSavedLogin)
#include "test_forget_saved_login.moc"
