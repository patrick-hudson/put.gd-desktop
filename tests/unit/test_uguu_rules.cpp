// Uguu settings, address and link rules (Qt Core only). Synthetic addresses only.
#include "storage/uguu/UguuCommon.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

using namespace putgd;
using namespace putgd::uguu;

namespace {
QJsonObject with(const QString& server, bool insecure = false) {
    auto s = defaults();
    s["server"] = server;
    s["allowInsecureHttp"] = insecure;
    return s;
}
QByteArray success(const QString& url, qint64 size = 5) {
    return QJsonDocument(QJsonObject{{"success", true}, {"files", QJsonArray{QJsonObject{{"hash", "abc"}, {"filename", "AbCdEfGh.png"}, {"url", url}, {"size", double(size)}, {"dupe", false}}}}}).toJson();
}
}

class UguuRulesTest final : public QObject {
    Q_OBJECT
private slots:
    void defaultsSaveWithNoServerYet() {
        const auto s = defaults();
        QVERIFY2(!validateSettings(s), qPrintable(validateSettings(s).message));
        QCOMPARE(s["server"].toString(), QString());
        QCOMPARE(s["allowInsecureHttp"].toBool(true), false);
        QCOMPARE(s.size(), settingKeys().size());
        for (const auto& key : s.keys()) QVERIFY(settingKeys().contains(key));
    }
    void aTypedAddressBecomesTheInstallsBase_data() {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("base");
        QTest::newRow("bare host") << "files.example.com" << "https://files.example.com";
        QTest::newRow("upload route") << "https://files.example.com/upload" << "https://files.example.com";
        QTest::newRow("upload.php") << "https://files.example.com/upload.php" << "https://files.example.com";
        QTest::newRow("trailing slash") << " https://files.example.com/ " << "https://files.example.com";
        QTest::newRow("api page") << "https://files.example.com/api.html" << "https://files.example.com";
        QTest::newRow("faq") << "https://files.example.com/faq" << "https://files.example.com";
        QTest::newRow("subfolder install") << "https://example.com/uguu/upload" << "https://example.com/uguu";
        QTest::newRow("port") << "https://files.example.com:8443/" << "https://files.example.com:8443";
        QTest::newRow("query dropped") << "https://files.example.com/?output=json" << "https://files.example.com";
        QTest::newRow("plain http kept") << "http://192.168.1.20:8080/" << "http://192.168.1.20:8080";
        QTest::newRow("not an address") << "ftp://files.example.com" << "";
        QTest::newRow("empty") << "   " << "";
    }
    void aTypedAddressBecomesTheInstallsBase() {
        QFETCH(QString, typed);
        QFETCH(QString, base);
        QCOMPARE(serverAddress(typed), base);
        if (!base.isEmpty()) QCOMPARE(serverAddress(base), base);
    }
    void serverAddressesFollowThePlainHttpRule() {
        QVERIFY(!validateSettings(with("https://files.example.com")));
        QVERIFY(!validateSettings(with("https://example.com/uguu")));
        // Plain HTTP to another computer only with the switch on; a loopback fixture always.
        QCOMPARE(validateSettings(with("http://192.168.1.20:8080")).code, QString("uguu_settings_invalid"));
        QCOMPARE(validateSettings(with("http://192.168.1.20:8080")).details["field"].toString(), QString("server"));
        QVERIFY(!validateSettings(with("http://192.168.1.20:8080", true)));
        QVERIFY(!validateSettings(with("http://127.0.0.1:4000")));
        QVERIFY(plainHttpAddress("http://192.168.1.20"));
        QVERIFY(!plainHttpAddress("http://127.0.0.1:4000"));
        QVERIFY(!plainHttpAddress("https://files.example.com"));
        // Only the base address is kept.
        QVERIFY(validateSettings(with("https://files.example.com/upload")));
        QVERIFY(validateSettings(with("https://files.example.com/")));
        QVERIFY(validateSettings(with("https://user@files.example.com")));
        QVERIFY(validateSettings(with("https://files.example.com?x=1")));
        QVERIFY(validateSettings(with("files.example.com")));
        auto s = with("https://files.example.com");
        s["extra"] = true;
        QVERIFY(validateSettings(s));
        s = with("https://files.example.com");
        s["requestTimeoutMs"] = 10;
        QCOMPARE(validateSettings(s).details["field"].toString(), QString("requestTimeoutMs"));
        s = with("https://files.example.com");
        s["allowInsecureHttp"] = "yes";
        QVERIFY(validateSettings(s));
        QCOMPARE(uploadUrl(with("https://example.com/uguu")).toString(), QString("https://example.com/uguu/upload.php"));
        QCOMPARE(serverLabel(with("https://files.example.com:8443")), QString("files.example.com:8443"));
    }
    void onlyALinkOnTheServersDomainIsAccepted_data() {
        QTest::addColumn<QString>("server");
        QTest::addColumn<QString>("link");
        QTest::addColumn<bool>("accepted");
        QTest::newRow("same host") << "https://uguu.example.com" << "https://uguu.example.com/AbCdEfGh.png" << true;
        QTest::newRow("sibling") << "https://uguu.example.com" << "https://files.example.com/AbCdEfGh.png" << false;
        QTest::newRow("public suffix sibling") << "https://example.co.uk" << "https://other.co.uk/AbCdEfGh.png" << false;
        QTest::newRow("file subdomain") << "https://example.com" << "https://a.example.com/AbCdEfGh.png" << true;
        QTest::newRow("files folder") << "https://example.com" << "https://example.com/files/AbCdEfGh.png" << true;
        QTest::newRow("double extension") << "https://example.com" << "https://example.com/AbCdEfGh.tar.gz" << true;
        QTest::newRow("no extension") << "https://example.com" << "https://example.com/AbCdEfGh" << true;
        QTest::newRow("long NAME_LENGTH") << "https://example.com" << QString("https://example.com/") + QString(100, 'a') + ".png" << true;
        QTest::newRow("https from a plain http server") << "http://192.168.1.20" << "https://192.168.1.20/AbCdEfGh.png" << true;
        QTest::newRow("other domain") << "https://uguu.example.com" << "https://files.example.net/AbCdEfGh.png" << false;
        QTest::newRow("whole tld") << "https://example.com" << "https://other.com/AbCdEfGh.png" << false;
        QTest::newRow("lookalike") << "https://example.com" << "https://evilexample.com/AbCdEfGh.png" << false;
        QTest::newRow("other ip") << "http://192.168.1.20" << "https://192.168.1.21/AbCdEfGh.png" << false;
        QTest::newRow("plain http link") << "https://example.com" << "http://example.com/AbCdEfGh.png" << false;
        QTest::newRow("this machine") << "https://example.com" << "https://localhost/AbCdEfGh.png" << false;
        QTest::newRow("query") << "https://example.com" << "https://example.com/AbCdEfGh.png?a=1" << false;
        QTest::newRow("fragment") << "https://example.com" << "https://example.com/AbCdEfGh.png#x" << false;
        QTest::newRow("user") << "https://example.com" << "https://me@example.com/AbCdEfGh.png" << false;
        QTest::newRow("dots") << "https://example.com" << "https://example.com/../AbCdEfGh.png" << false;
        QTest::newRow("encoded") << "https://example.com" << "https://example.com/Ab%2FCd.png" << false;
        QTest::newRow("folder only") << "https://example.com" << "https://example.com/" << false;
        QTest::newRow("space") << "https://example.com" << "https://example.com/Ab Cd.png" << false;
    }
    void onlyALinkOnTheServersDomainIsAccepted() {
        QFETCH(QString, server);
        QFETCH(QString, link);
        QFETCH(bool, accepted);
        QString why;
        const auto result = acceptedLink(with(server, server.startsWith("http:")), success(link), 5, &why);
        QCOMPARE(!result.isEmpty(), accepted);
        if (accepted) QCOMPARE(result, link);
        else QVERIFY(!why.isEmpty() && !why.contains(link));
    }
    void theReplyMustBeOneSuccessfulFileOfTheSentSize() {
        const auto s = with("https://example.com");
        QString why;
        QVERIFY(!acceptedLink(s, success("https://example.com/AbCdEfGh.png", 5), 5, &why).isEmpty());
        QVERIFY(acceptedLink(s, success("https://example.com/AbCdEfGh.png", 6), 5, &why).isEmpty());
        QVERIFY(why.contains("size"));
        QVERIFY(acceptedLink(s, "{\"success\":true,\"files\":[{\"url\":\"https://example.com/AbCdEfGh.png\",\"size\":5.5}]}", 5, &why).isEmpty());
        QVERIFY(acceptedLink(s, "{\"success\":true,\"files\":[{\"url\":\"https://example.com/AbCdEfGh.png\",\"size\":1e30}]}", 5, &why).isEmpty());
        QVERIFY(acceptedLink(s, "{\"success\":true,\"files\":[{\"url\":\"https://example.com/AbCdEfGh.png\",\"size\":\"5\"}]}", 5, &why).isEmpty());
        QVERIFY(acceptedLink(s, "https://example.com/AbCdEfGh.png", 5, &why).isEmpty());
        QVERIFY(acceptedLink(s, "{\"success\":false,\"files\":[{\"url\":\"https://example.com/AbCdEfGh.png\"}]}", 5, &why).isEmpty());
        QVERIFY(acceptedLink(s, "{\"success\":\"true\",\"files\":[{\"url\":\"https://example.com/AbCdEfGh.png\"}]}", 5, &why).isEmpty());
        QVERIFY(acceptedLink(s, "{\"success\":true,\"files\":[]}", 5, &why).isEmpty());
        QVERIFY(acceptedLink(s, "{\"success\":true,\"files\":[{\"url\":1}]}", 5, &why).isEmpty());
        // Uguu leaves size out in no version, but a reply without one is still judged by its link.
        QVERIFY(!acceptedLink(s, "{\"success\":true,\"files\":[{\"url\":\"https://example.com/AbCdEfGh.png\"}]}", 5, &why).isEmpty());
    }
    void errorRepliesAreQuotedOnlyAsPlainText() {
        QCOMPARE(replyDescription("{\"success\":false,\"errorcode\":415,\"description\":\"Filetype not allowed\"}"), QString("Filetype not allowed"));
        QVERIFY(isUguuRefusal("{\"success\":false,\"errorcode\":415,\"description\":\"Filetype not allowed\"}"));
        QVERIFY(!isUguuRefusal("{\"success\":true}"));
        QVERIFY(!isUguuRefusal("<html>413</html>"));
        QVERIFY(isNoFileRefusal("{\"success\":false,\"errorcode\":400,\"description\":\"No input file(s)\"}"));
        QVERIFY(!isNoFileRefusal("{\"success\":false,\"errorcode\":401,\"description\":\"Unauthorized\"}"));
        QVERIFY(!isNoFileRefusal("{\"success\":false,\"errorcode\":400,\"description\":\"Bad request\"}"));
        QCOMPARE(replyDescription("<html><title>413 Request Entity Too Large</title></html>"), QString());
        QCOMPARE(replyDescription("ERROR: (400) No input file(s)"), QString("ERROR: (400) No input file(s)"));
        QCOMPARE(replyDescription("line one\nline\ttwo"), QString("line one line two"));
        // Direction overrides and other invisible characters never reach a message.
        QCOMPARE(replyDescription(QString::fromUtf8("abc‮def").toUtf8()), QString("abc def"));
        QVERIFY(replyDescription(QByteArray(1000, 'a'), 160).size() <= 161);
    }
};

QTEST_GUILESS_MAIN(UguuRulesTest)
#include "test_uguu_rules.moc"
