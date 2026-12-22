// #3090: removing a destination deletes its login from the keychain, and only that one. The keychain is a fake here;
// nothing reaches the OS store.
#include "app/SetupService.h"
#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>
using namespace putgd;
namespace {
struct FakeKeychain final : CredentialStore {
    QStringList deleted;
    Error refusal;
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
    void use(const QStringList& ids, const QJsonObject& encrypt = {}) {
        auto document = test::configuration(dir.path(), true);
        const auto model = test::configuration(dir.path())["profiles"].toArray().first().toObject();
        QJsonArray profiles;
        for (const auto& id : ids) {
            auto profile = model;
            profile["id"] = id;
            profile["label"] = "Synthetic " + id;
            profile["credentials"] = keychain(login);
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
    // Older encrypted links need their passphrase, so an entry that holds one stays.
    void anEncryptedLinksPassphraseStays() {
        Rig rig;
        rig.use({"first"}, {{"mode", "off"}, {"passphraseCredentials", keychain(login)}});
        rig.storeLogin("first");
        QCOMPARE(rig.run("forgetCredentials", "first")["result"].toObject()["kept"].toString(), QString("shared"));
        QVERIFY(rig.store.deleted.isEmpty());
    }
    void anEntryPutgdDidNotSaveStays() {
        Rig rig;
        rig.use({"first"});
        QCOMPARE(rig.run("forgetCredentials", "first")["result"].toObject()["kept"].toString(), QString("not_saved_by_putgd"));
        QVERIFY(rig.store.deleted.isEmpty());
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
