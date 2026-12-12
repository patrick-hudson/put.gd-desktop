#include "storage/gdrive/GDriveCommon.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <QUrl>

using namespace putgd;
using namespace putgd::gdrive;

class GDriveRulesTest final : public QObject {
    Q_OBJECT
private slots:
    void defaultsAndValidSettings() {
        auto s = defaults();
        QVERIFY2(!validateSettings(s), qPrintable(validateSettings(s).message));
        s["accountId"] = QStringLiteral("01234567890123456789");
        s["accountName"] = QStringLiteral("Alex Tester");
        s["folderId"] = QStringLiteral("root");
        s["folderName"] = QStringLiteral("My Drive (root)");
        s["shareByDefault"] = false;
        QVERIFY2(!validateSettings(s), qPrintable(validateSettings(s).message));
        s["folderId"] = QStringLiteral("1AbCdEfGhIjKlMnOpQrStUvWxYz_0123-45");
        s["folderName"] = QStringLiteral("put.gd");
        QVERIFY2(!validateSettings(s), qPrintable(validateSettings(s).message));
        s["apiUrl"] = QStringLiteral("http://127.0.0.1:18080");
        QVERIFY2(!validateSettings(s), qPrintable(validateSettings(s).message));
        QVERIFY(isLoopbackUrl(s["apiUrl"].toString()));
        QCOMPARE(canonicalApiUrl(defaults()), QStringLiteral("https://www.googleapis.com"));
        QCOMPARE(canonicalApiUrl({{"apiUrl", QStringLiteral("https://WWW.GOOGLEAPIS.COM:443/")}}),
                 QStringLiteral("https://www.googleapis.com"));
    }

    void rejectsInvalidSettings() {
        {
            auto s = defaults();
            s["apiUrl"] = QStringLiteral("https://evil.example.com");
            QVERIFY(validateSettings(s));
        }
        {
            auto s = defaults();
            s["apiUrl"] = QStringLiteral("http://www.googleapis.com");
            QVERIFY(validateSettings(s));
        }
        {
            auto s = defaults();
            s["apiUrl"] = QStringLiteral("https://www.googleapis.com/drive/v3");
            QVERIFY(validateSettings(s));
        }
        {
            auto s = defaults();
            s["folderId"] = QStringLiteral("../etc/passwd");
            QVERIFY(validateSettings(s));
        }
        {
            auto s = defaults();
            s["folderName"] = QStringLiteral("bad\nname");
            QVERIFY(validateSettings(s));
        }
        {
            auto s = defaults();
            s["accountId"] = QStringLiteral("bad id with spaces");
            QVERIFY(validateSettings(s));
        }
        {
            auto s = defaults();
            s["shareByDefault"] = QStringLiteral("yes");
            QVERIFY(validateSettings(s));
        }
        {
            auto s = defaults();
            s["connectTimeoutMs"] = 500;
            QVERIFY(validateSettings(s));
        }
        {
            auto s = defaults();
            s["extra"] = QStringLiteral("nope");
            QVERIFY(validateSettings(s));
        }
    }

    void queryEscapingAndFileNames() {
        QCOMPARE(escapeQueryString(QStringLiteral("plain.png")), QStringLiteral("plain.png"));
        QCOMPARE(escapeQueryString(QStringLiteral("it's a \\test'")), QStringLiteral("it\\'s a \\\\test\\'"));
        QVERIFY(validFileName(QStringLiteral("Screenshot 2026-12-06.png")));
        QVERIFY(!validFileName(QString()));
        QVERIFY(!validFileName(QStringLiteral(".")));
        QVERIFY(!validFileName(QStringLiteral("..")));
        QVERIFY(!validFileName(QStringLiteral("a/b.png")));
        QVERIFY(!validFileName(QStringLiteral("a\\b.png")));
        QVERIFY(!validFileName(QStringLiteral("a\nb.png")));
        QVERIFY(!validFileName(QString(256, QLatin1Char('x'))));
    }

    void pkceS256Rfc7636Vector() {
        // RFC 7636 Appendix B exact test vector.
        const QString verifier = QStringLiteral("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk");
        const QString expected = QStringLiteral("E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
        QCOMPARE(computePkceChallengeS256(verifier), expected);
    }

    void oauthClientJsonParser() {
        const QString valid = QStringLiteral(
            "{\"installed\":{"
            "\"client_id\":\"1234567890-abc.apps.googleusercontent.com\","
            "\"client_secret\":\"GOCSPX-synthetic-client-value\","
            "\"auth_uri\":\"https://accounts.google.com/o/oauth2/auth\","
            "\"token_uri\":\"https://oauth2.googleapis.com/token\""
            "}}");
        Error err;
        const auto parsed = parseOAuthClientJson(valid, false, &err);
        QVERIFY2(parsed.has_value(), qPrintable(err.message));
        QCOMPARE(parsed->clientId, QStringLiteral("1234567890-abc.apps.googleusercontent.com"));
        QCOMPARE(parsed->authUri, defaultAuthUri); // Legacy auth_uri upgraded to v2
        QCOMPARE(parsed->tokenUri, defaultTokenUri);
        QCOMPARE(parsed->revokeUri, defaultRevokeUri);

        // Rejects web client JSON.
        const QString webJson = QStringLiteral("{\"web\":{\"client_id\":\"id\",\"client_secret\":\"sec\"}}");
        QVERIFY(!parseOAuthClientJson(webJson, false, &err));
        QVERIFY(err.message.contains(QStringLiteral("Desktop app")));

        // Rejects service account JSON.
        const QString saJson = QStringLiteral("{\"type\":\"service_account\",\"client_email\":\"a@b.iam.gserviceaccount.com\"}");
        QVERIFY(!parseOAuthClientJson(saJson, false, &err));
        QVERIFY(err.message.contains(QStringLiteral("Service Account")));

        // Rejects arbitrary HTTPS endpoints.
        const QString evilEndpoint = QStringLiteral(
            "{\"installed\":{"
            "\"client_id\":\"id\","
            "\"client_secret\":\"sec\","
            "\"token_uri\":\"https://evil.example.com/token\""
            "}}");
        QVERIFY(!parseOAuthClientJson(evilEndpoint, false, &err));

        // Allows loopback endpoints only when allowLoopbackEndpoints is true.
        const QString loopbackJson = QStringLiteral(
            "{\"installed\":{"
            "\"client_id\":\"test-client\","
            "\"client_secret\":\"test-secret\","
            "\"auth_uri\":\"http://127.0.0.1:9999/o/oauth2/v2/auth\","
            "\"token_uri\":\"http://127.0.0.1:9999/token\","
            "\"revoke_uri\":\"http://127.0.0.1:9999/revoke\""
            "}}");
        QVERIFY(!parseOAuthClientJson(loopbackJson, false, &err));
        QVERIFY(parseOAuthClientJson(loopbackJson, true, &err).has_value());
    }

    void authAndUploadUrlValidation() {
        const auto prod = defaults();
        const QUrl goodAuth(QStringLiteral(
            "https://accounts.google.com/o/oauth2/v2/auth?client_id=cid&redirect_uri=http%3A%2F%2F127.0.0.1%3A45123%2Fcallback"
            "&response_type=code&scope=https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fdrive.file"
            "&code_challenge=abc&code_challenge_method=S256&state=xyz"));
        QVERIFY(authUrlAllowed(goodAuth, prod));

        // Wrong scope refused.
        const QUrl broadScope(QStringLiteral(
            "https://accounts.google.com/o/oauth2/v2/auth?client_id=cid&redirect_uri=http%3A%2F%2F127.0.0.1%3A45123%2Fcallback"
            "&response_type=code&scope=https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fdrive"
            "&code_challenge=abc&code_challenge_method=S256&state=xyz"));
        QVERIFY(!authUrlAllowed(broadScope, prod));

        // Non-loopback redirect_uri refused.
        const QUrl evilRedirect(QStringLiteral(
            "https://accounts.google.com/o/oauth2/v2/auth?client_id=cid&redirect_uri=https%3A%2F%2Fevil.example%2Fcallback"
            "&response_type=code&scope=https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fdrive.file"
            "&code_challenge=abc&code_challenge_method=S256&state=xyz"));
        QVERIFY(!authUrlAllowed(evilRedirect, prod));

        // Upload URI validation.
        QVERIFY(validUploadUri(QStringLiteral("https://www.googleapis.com/upload/drive/v3/files?uploadType=resumable&upload_id=abc"), prod));
        QVERIFY(!validUploadUri(QStringLiteral("https://evil.example.com/upload/drive/v3/files?upload_id=abc"), prod));
        QVERIFY(!validUploadUri(QStringLiteral("http://127.0.0.1:9000/upload/drive/v3/files?upload_id=abc"), prod));

        auto local = defaults();
        local["apiUrl"] = QStringLiteral("http://127.0.0.1:9000");
        QVERIFY(validUploadUri(QStringLiteral("http://127.0.0.1:9000/upload/drive/v3/files?upload_id=abc"), local));
        QVERIFY(!validUploadUri(QStringLiteral("http://127.0.0.1:9001/upload/drive/v3/files?upload_id=abc"), local));
    }

    void diagnosticsAndTestJournalRedaction() {
        auto s = defaults();
        s["accountId"] = QStringLiteral("perm-123");
        s["accountName"] = QStringLiteral("Alex Example");
        s["folderId"] = QStringLiteral("folder-abc");
        s["folderName"] = QStringLiteral("Private Screenshots");
        const auto diag = diagnosticSettings(s);
        QCOMPARE(diag["accountSet"].toBool(), true);
        QCOMPARE(diag["folderSet"].toBool(), true);
        QCOMPARE(diag["isRootFolder"].toBool(), false);
        QVERIFY(!diag.contains(QStringLiteral("accountName")));
        QVERIFY(!diag.contains(QStringLiteral("folderId")));
        QVERIFY(!diag.contains(QStringLiteral("folderName")));

        const QJsonObject dirty{
            {"uploadId", QStringLiteral("https://www.googleapis.com/upload/drive/v3/files?uploadType=resumable&upload_id=secret-token")},
            {"accessToken", QStringLiteral("ya29.secret")},
            {"refreshToken", QStringLiteral("1//secret")},
            {"phase", QStringLiteral("synthetic_resumable_started")}};
        const auto clean = redactSensitiveTestFields(dirty).toObject();
        QCOMPARE(clean["uploadId"].toString(), QStringLiteral("https://www.googleapis.com/upload/drive/v3/files"));
        QVERIFY(!clean.contains(QStringLiteral("accessToken")));
        QVERIFY(!clean.contains(QStringLiteral("refreshToken")));
        QCOMPARE(clean["phase"].toString(), QStringLiteral("synthetic_resumable_started"));
    }

    void namedCredentialsContract() {
        const QJsonObject profile{{"provider", providerId}, {"settings", defaults()}};
        QStringList names;
        QVERIFY(!namedCredentials(profile, {}, &names));
        QCOMPARE(names, (QStringList{oauthClientKey(), oauthSessionKey()}));

        // Direct injection of oauthSessionJson is refused.
        QVERIFY(namedCredentials(profile, {{oauthSessionKey(), QStringLiteral("{}")}}));

        // Clearing custom client with empty string is allowed.
        QVERIFY(!namedCredentials(profile, {{oauthClientKey(), QString()}}));

        // Valid installed JSON passes.
        const QString valid = QStringLiteral("{\"installed\":{\"client_id\":\"cid\",\"client_secret\":\"sec\"}}");
        QVERIFY(!namedCredentials(profile, {{oauthClientKey(), valid}}));
    }
};

QTEST_GUILESS_MAIN(GDriveRulesTest)
#include "test_gdrive_rules.moc"
