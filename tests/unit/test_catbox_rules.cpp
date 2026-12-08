// Catbox and Litterbox rules, and the provider-neutral per-file rule (ProviderCapabilities::
// fileProblem) every pre-upload surface asks. Qt Core only; no network.
#include "core/StorageProvider.h"
#include "storage/catbox/CatboxCommon.h"
#include <QJsonArray>
#include <QTest>
using namespace putgd;
class CatboxRulesTest : public QObject {
    Q_OBJECT
private slots:
    void defaultsValidate() {
        for (const auto& id : {catbox::catboxId, catbox::litterboxId}) {
            const auto settings = catbox::defaults(id);
            QVERIFY2(!catbox::validateSettings(id, settings), qPrintable(catbox::validateSettings(id, settings).message));
            QCOMPARE(QStringList(settings.keys()), [&] { auto keys = catbox::settingKeys(id); keys.sort(); return keys; }());
        }
        QCOMPARE(catbox::defaults(catbox::litterboxId)["expiry"].toString(), QString("24h"));
        QCOMPARE(catbox::defaults(catbox::catboxId)["useUserhash"].toBool(true), false);
    }
    void settingsRefuseAnythingButTheServiceOrALoopbackFixture() {
        auto settings = catbox::defaults(catbox::catboxId);
        settings["apiUrl"] = "https://catbox.example/user/api.php";
        QVERIFY(catbox::validateSettings(catbox::catboxId, settings));
        settings["apiUrl"] = "http://catbox.moe/user/api.php";
        QVERIFY(catbox::validateSettings(catbox::catboxId, settings));
        settings["apiUrl"] = "http://127.0.0.1:8080/user/api.php";
        QVERIFY(!catbox::validateSettings(catbox::catboxId, settings));
        settings["apiUrl"] = "http://user@127.0.0.1:8080/user/api.php";
        QVERIFY(catbox::validateSettings(catbox::catboxId, settings));
        // Each type keeps only its own keys.
        auto litter = catbox::defaults(catbox::litterboxId);
        litter["useUserhash"] = true;
        QVERIFY(catbox::validateSettings(catbox::litterboxId, litter));
        auto cat = catbox::defaults(catbox::catboxId);
        cat["expiry"] = "1h";
        QVERIFY(catbox::validateSettings(catbox::catboxId, cat));
        for (const auto& expiry : catbox::expiries()) {
            litter = catbox::defaults(catbox::litterboxId);
            litter["expiry"] = expiry;
            QVERIFY(!catbox::validateSettings(catbox::litterboxId, litter));
        }
        litter["expiry"] = "48h";
        QVERIFY(catbox::validateSettings(catbox::litterboxId, litter));
        // Every field is required: the helper has no defaults of its own.
        for (const auto& id : {catbox::catboxId, catbox::litterboxId})
            for (const auto& key : catbox::settingKeys(id)) {
                auto missing = catbox::defaults(id);
                missing.remove(key);
                QVERIFY2(catbox::validateSettings(id, missing), qPrintable(id + "/" + key));
            }
        cat = catbox::defaults(catbox::catboxId);
        cat["useUserhash"] = "yes";
        QVERIFY(catbox::validateSettings(catbox::catboxId, cat));
        cat = catbox::defaults(catbox::catboxId);
        cat["requestTimeoutMs"] = 10;
        QVERIFY(catbox::validateSettings(catbox::catboxId, cat));
        QVERIFY(catbox::validateSettings("custom-http", cat));
    }
    void expiryWords() {
        QCOMPARE(catbox::expiryLabel("1h"), QString("1 hour"));
        QCOMPARE(catbox::expiryLabel("12h"), QString("12 hours"));
        QCOMPARE(catbox::expiryLabel("24h"), QString("24 hours"));
        QCOMPARE(catbox::expiryLabel("72h"), QString("72 hours"));
        QCOMPARE(catbox::expirySeconds("72h"), qint64(72 * 3600));
    }
    void userhashShapeAndNamedCredentials() {
        QVERIFY(catbox::validUserhash("SyntheticUserhash0123456789"));
        QVERIFY(!catbox::validUserhash("short"));
        QVERIFY(!catbox::validUserhash("has space in it 123"));
        QVERIFY(!catbox::validUserhash("quote\"breaks0123"));
        QVERIFY(!catbox::validUserhash(QString(129, 'a')));
        QVERIFY(!catbox::validUserhash("SyntheticUserhash0123456789\n"));
        const QJsonObject cat{{"provider", catbox::catboxId}, {"settings", catbox::defaults(catbox::catboxId)}};
        QStringList names;
        QVERIFY(!catbox::namedCredentials(cat, {}, &names));
        QCOMPARE(names, QStringList{catbox::userhashKey()});
        QVERIFY(!catbox::namedCredentials(cat, {{catbox::userhashKey(), "SyntheticUserhash0123456789"}}));
        // An empty value clears it.
        QVERIFY(!catbox::namedCredentials(cat, {{catbox::userhashKey(), QString()}}));
        QCOMPARE(catbox::namedCredentials(cat, {{catbox::userhashKey(), "not a hash!"}}).code, QString("credential_invalid"));
        QCOMPARE(catbox::namedCredentials(cat, {{"token", "x"}}).code, QString("credential_invalid"));
        const QJsonObject litter{{"provider", catbox::litterboxId}, {"settings", catbox::defaults(catbox::litterboxId)}};
        QVERIFY(!catbox::namedCredentials(litter, {}, &names));
        QVERIFY(names.isEmpty());
        QCOMPARE(catbox::namedCredentials(litter, {{catbox::userhashKey(), "SyntheticUserhash0123456789"}}).code, QString("credential_invalid"));
        QVERIFY(catbox::usesUserhash(catbox::catboxId, {{"useUserhash", true}}));
        QVERIFY(!catbox::usesUserhash(catbox::litterboxId, {{"useUserhash", true}}));
    }
    void linkFileNames() {
        QCOMPARE(catbox::fileNameOfLink("https://files.catbox.moe/eh871k.png"), QString("eh871k.png"));
        QCOMPARE(catbox::fileNameOfLink("https://files.catbox.moe/eh871k"), QString("eh871k"));
        QVERIFY(catbox::fileNameOfLink("https://files.catbox.moe/a/b.png").isEmpty());
        QVERIFY(catbox::fileNameOfLink("https://files.catbox.moe/a b.png").isEmpty());
    }
    void quotedReplyTextIsOneShortLine() {
        QCOMPARE(catbox::quotable("  File type\nnot allowed.\r\n"), QString("File type not allowed."));
        QVERIFY(catbox::quotable(QString(500, 'x')).size() <= 162);
        QVERIFY(!catbox::quotable(QString("a\x01" "b")).contains(QChar(1)));
    }
    // The provider-neutral rule: Catbox's lists, and an image-only host's accepted types.
    void fileRulesApplyByNameAndSize() {
        ProviderCapabilities caps;
        caps.maximumObjectBytes = catbox::catboxMaximumBytes;
        caps.refusedTypes = catbox::refusedTypes();
        caps.typeMaximumBytes.insert("gif", catbox::catboxGifMaximumBytes);
        QVERIFY(caps.hasFileRules());
        QCOMPARE(caps.maximumBytesFor("a.GIF"), catbox::catboxGifMaximumBytes);
        QCOMPARE(caps.maximumBytesFor("a.mp4"), catbox::catboxMaximumBytes);
        QVERIFY(!caps.fileProblem("a.png", 10));
        QCOMPARE(caps.fileProblem("a.exe", 10, "Catbox").code, QString("destination_type_unsupported"));
        QCOMPARE(caps.fileProblem("a.exe", 10, "Catbox").message, QString("Catbox doesn't accept .exe files."));
        QCOMPARE(caps.fileProblem("letter.docx", 10).message, QString("This destination doesn't accept .docx files."));
        QVERIFY(!caps.fileProblem("archive.doc.zip", 10));
        // A dotfile has no extension: it isn't ".bashrc" refused as a type.
        QVERIFY(!caps.fileProblem(".bashrc", 10));
        const auto gif = caps.fileProblem("anim.gif", catbox::catboxGifMaximumBytes + 1024 * 1024, "Catbox");
        QCOMPARE(gif.code, QString("destination_object_too_large"));
        QCOMPARE(gif.message, QString("This file is 21 MB. Catbox accepts .gif files up to 20 MB."));
        QCOMPARE(gif.details["maximumObjectBytes"].toDouble(), double(catbox::catboxGifMaximumBytes));
        const auto big = caps.fileProblem("clip.mp4", catbox::catboxMaximumBytes + 512 * 1024, "Catbox");
        QCOMPARE(big.message, QString("This file is 200.5 MB. Catbox accepts files up to 200 MB."));
        // An image-only host: only its types, whatever the size.
        ProviderCapabilities images;
        images.acceptedTypes = {"png", "jpg", "jpeg", "gif", "webp"};
        QVERIFY(!images.fileProblem("a.PNG", 10));
        QCOMPARE(images.fileProblem("clip.mp4", 10, "Images").message, QString("Images doesn't accept .mp4 files."));
        QCOMPARE(images.fileProblem("README", 10).message, QString("This destination doesn't accept files without an extension."));
        // The JSON every surface reads carries the same rules.
        const auto json = caps.toJson();
        QCOMPARE(json["refusedTypes"].toArray().size(), 5);
        QCOMPARE(json["typeMaximumBytes"].toObject()["gif"].toDouble(), double(catbox::catboxGifMaximumBytes));
        QVERIFY(!json.contains("acceptedTypes"));
        QVERIFY(!ProviderCapabilities{}.hasFileRules());
    }
};
QTEST_GUILESS_MAIN(CatboxRulesTest)
#include "test_catbox_rules.moc"
