#include "storage/dropbox/DropboxCommon.h"
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <QUrl>

using namespace putgd;
using namespace putgd::dropbox;

class DropboxRulesTest final : public QObject {
    Q_OBJECT
private slots:
    void defaultsAndValidSettingsPass() {
        auto s = defaults();
        QVERIFY2(!validateSettings(s), qPrintable(validateSettings(s).message));
        QCOMPARE(canonicalApiUrl(s), defaultApiUrl);
        QCOMPARE(contentApiBase(s), defaultContentUrl);
        QCOMPARE(authUriFor(s), defaultAuthUri);
        QCOMPARE(tokenUriFor(s), defaultTokenUri);
        QCOMPARE(revokeUriFor(s), defaultRevokeUri);

        s["accountId"] = QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc");
        s["accountName"] = QStringLiteral("Alex Synthetic");
        s["folderPath"] = QStringLiteral("/Screenshots");
        s["folderName"] = QStringLiteral("Screenshots");
        s["shareByDefault"] = false;
        QVERIFY(!validateSettings(s));

        s["folderPath"] = QStringLiteral("/Work/2026");
        QVERIFY(!validateSettings(s));

        // Loopback test fixture API URL switches content/auth/token/revoke origins to loopback.
        s["apiUrl"] = QStringLiteral("http://127.0.0.1:41234");
        QVERIFY(!validateSettings(s));
        QVERIFY(isLoopbackUrl(s["apiUrl"].toString()));
        QCOMPARE(contentApiBase(s), QStringLiteral("http://127.0.0.1:41234"));
        QCOMPARE(authUriFor(s), QStringLiteral("http://127.0.0.1:41234/oauth2/authorize"));
        QCOMPARE(tokenUriFor(s), QStringLiteral("http://127.0.0.1:41234/oauth2/token"));
        QCOMPARE(revokeUriFor(s), QStringLiteral("http://127.0.0.1:41234/2/auth/token/revoke"));
    }

    void rejectsInvalidSettingsAndPaths() {
        auto badApi = defaults();
        badApi["apiUrl"] = QStringLiteral("https://evil.example.com");
        QCOMPARE(validateSettings(badApi).code, QStringLiteral("dropbox_settings_invalid"));

        auto extraKey = defaults();
        extraKey["unexpected"] = true;
        QCOMPARE(validateSettings(extraKey).code, QStringLiteral("dropbox_settings_invalid"));

        auto missingKey = defaults();
        missingKey.remove(QStringLiteral("folderPath"));
        QCOMPARE(validateSettings(missingKey).code, QStringLiteral("dropbox_settings_invalid"));

        for (const QString& badPath : {
                 QStringLiteral("/"),
                 QStringLiteral("Screenshots"),
                 QStringLiteral("/Screenshots/"),
                 QStringLiteral("/a//b"),
                 QStringLiteral("/.."),
                 QStringLiteral("/a/../b"),
                 QStringLiteral("/a/./b"),
                 QStringLiteral("/bad\\slash"),
                 QStringLiteral("/bad\nline")}) {
            QVERIFY2(!validFolderPath(badPath), qPrintable(badPath));
            auto s = defaults();
            s["folderPath"] = badPath;
            QCOMPARE(validateSettings(s).code, QStringLiteral("dropbox_settings_invalid"));
        }

        QVERIFY(validFolderPath(QStringLiteral("")));
        QVERIFY(validFolderPath(QStringLiteral("/put.gd")));
        QVERIFY(validFolderPath(QStringLiteral("/Work/Screenshots 2026")));
        QCOMPARE(joinDropboxPath(QString(), QStringLiteral("shot.png")), QStringLiteral("/shot.png"));
        QCOMPARE(joinDropboxPath(QStringLiteral("/Work"), QStringLiteral("shot.png")), QStringLiteral("/Work/shot.png"));

        auto badTimeout = defaults();
        badTimeout["connectTimeoutMs"] = 500;
        QCOMPARE(validateSettings(badTimeout).code, QStringLiteral("dropbox_settings_invalid"));
    }

    void encodesDropboxApiArgAsStrictAsciiJson() {
        const QJsonObject arg{
            {"path", QString::fromUtf8("/café/截图-📷.png")},
            {"mode", QStringLiteral("add")},
            {"autorename", false}};
        const QByteArray encoded = encodeDropboxApiArg(arg);
        for (const char ch : encoded) {
            const unsigned char u = static_cast<unsigned char>(ch);
            QVERIFY2(u >= 0x20 && u <= 0x7e, "Dropbox-API-Arg must contain only printable US-ASCII");
        }
        QVERIFY(encoded.contains("\\u00e9"));
        QVERIFY(encoded.contains("\\ud83d\\udcf7"));
        const auto parsed = QJsonDocument::fromJson(encoded).object();
        QCOMPARE(parsed["path"].toString(), QString::fromUtf8("/café/截图-📷.png"));
        QCOMPARE(parsed["mode"].toString(), QStringLiteral("add"));
    }

    void pkceS256MatchesRfc7636Vector() {
        // RFC 7636 Appendix B test vector.
        const QString verifier = QStringLiteral("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk");
        QCOMPARE(computePkceChallengeS256(verifier), QStringLiteral("E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"));
    }

    void contentHashMatchesDropboxSpecification() {
        // Empty file: SHA256("")
        QCOMPARE(computeContentHash(QByteArrayView()),
                 QByteArray("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

        // Single block (< 4 MiB): SHA256(SHA256_raw(data))
        const QByteArray small("hello dropbox");
        const QByteArray expectedSmall = QCryptographicHash::hash(
            QCryptographicHash::hash(small, QCryptographicHash::Sha256), QCryptographicHash::Sha256).toHex().toLower();
        QCOMPARE(computeContentHash(small), expectedSmall);

        // Two blocks (4 MiB + 17 bytes)
        QByteArray block1(contentHashBlockBytes, 'A');
        QByteArray block2(17, 'B');
        QByteArray combined = block1 + block2;
        const QByteArray d1 = QCryptographicHash::hash(block1, QCryptographicHash::Sha256);
        const QByteArray d2 = QCryptographicHash::hash(block2, QCryptographicHash::Sha256);
        const QByteArray expectedTwo = QCryptographicHash::hash(d1 + d2, QCryptographicHash::Sha256).toHex().toLower();
        QCOMPARE(computeContentHash(combined), expectedTwo);

        // Non-secret appNamespaceHash distinguishes distinct App keys without exposing raw keys.
        const QString ns1 = appNamespaceHash(QStringLiteral("app-key-one"));
        const QString ns2 = appNamespaceHash(QStringLiteral("app-key-two"));
        QVERIFY(ns1.startsWith(QLatin1String("sha256:")));
        QCOMPARE(ns1.size(), 7 + 32);
        QVERIFY(ns1 != ns2);
        QVERIFY(!ns1.contains(QLatin1String("app-key-one")));
        QVERIFY(appNamespaceHash(QString()).isEmpty());
        QCOMPARE(hasBuiltInOAuthClient(), !builtInAppNamespace().isEmpty());
        if (hasBuiltInOAuthClient()) {
            QVERIFY(builtInAppNamespace().startsWith(QLatin1String("sha256:")));
            QCOMPARE(builtInAppNamespace().size(), 7 + 32);
        }
    }

    void validatesAuthUrlAndRedirectPool() {
        const auto prod = defaults();
        const QUrl good(QStringLiteral(
            "https://www.dropbox.com/oauth2/authorize?client_id=testappkey123"
            "&redirect_uri=http%3A%2F%2F127.0.0.1%3A45821%2Fcallback"
            "&response_type=code&token_access_type=offline"
            "&scope=account_info.read%20files.metadata.read%20files.content.write%20sharing.read%20sharing.write"
            "&code_challenge=abc123&code_challenge_method=S256&state=xyz789"));
        QVERIFY(authUrlAllowed(good, prod));

        // Port 45824 (top of pool) passes; 45820 and 45825 are rejected.
        QUrl portMax(good.toString().replace(QStringLiteral("45821"), QStringLiteral("45824")));
        QVERIFY(authUrlAllowed(portMax, prod));
        QUrl portLow(good.toString().replace(QStringLiteral("45821"), QStringLiteral("45820")));
        QVERIFY(!authUrlAllowed(portLow, prod));
        QUrl portHigh(good.toString().replace(QStringLiteral("45821"), QStringLiteral("45825")));
        QVERIFY(!authUrlAllowed(portHigh, prod));

        // Must never request files.content.read.
        QUrl broadScope(good.toString().replace(QStringLiteral("sharing.write"), QStringLiteral("sharing.write%20files.content.read")));
        QVERIFY(!authUrlAllowed(broadScope, prod));

        // Loopback auth URL rejected for production settings, accepted for loopback settings.
        QUrl loopAuth(good.toString().replace(QStringLiteral("https://www.dropbox.com"), QStringLiteral("http://127.0.0.1:41000")));
        QVERIFY(!authUrlAllowed(loopAuth, prod));
        auto loopSettings = defaults();
        loopSettings["apiUrl"] = QStringLiteral("http://127.0.0.1:41000");
        QVERIFY(authUrlAllowed(loopAuth, loopSettings));

        QVERIFY(scopeSatisfiesRequired(oauthScope));
        QVERIFY(!scopeSatisfiesRequired(QStringLiteral("account_info.read files.metadata.read")));
    }

    void sessionSerializationNamedCredentialsAndRedaction() {
        OAuthSession s;
        s.refreshToken = QStringLiteral("rt-123");
        s.accessToken = QStringLiteral("at-456");
        s.expiresAt = 1800000000;
        s.appKey = QStringLiteral("appkey-abc");
        s.tokenUri = defaultTokenUri;
        s.revokeUri = defaultRevokeUri;
        s.accountId = QStringLiteral("dbid:test-1");
        s.accountEmail = QStringLiteral("alex@example.test");
        s.accountName = QStringLiteral("Alex Synthetic");
        s.apiOrigin = defaultApiUrl;

        const auto parsed = parseOAuthSessionJson(serializeOAuthSession(s));
        QVERIFY(parsed.has_value());
        QCOMPARE(parsed->refreshToken, s.refreshToken);
        QCOMPARE(parsed->appKey, s.appKey);
        QCOMPARE(parsed->accountId, s.accountId);

        // R5-2: Malformed/whitespace-only accountId and invalid appKey are rejected by parseOAuthSessionJson.
        auto badSpaceAcct = s;
        badSpaceAcct.accountId = QStringLiteral("   ");
        QVERIFY(!parseOAuthSessionJson(serializeOAuthSession(badSpaceAcct)).has_value());
        auto badCharsAcct = s;
        badCharsAcct.accountId = QStringLiteral("dbid:bad id");
        QVERIFY(!parseOAuthSessionJson(serializeOAuthSession(badCharsAcct)).has_value());
        auto badAppKey = s;
        badAppKey.appKey = QStringLiteral("bad key");
        QVERIFY(!parseOAuthSessionJson(serializeOAuthSession(badAppKey)).has_value());

        const QJsonObject profile{{"provider", providerId}, {"settings", defaults()}};
        QStringList names;
        QVERIFY(!namedCredentials(profile, {}, &names));
        QCOMPARE(names, QStringList({appKeyKey(), oauthSessionKey()}));
        QVERIFY(!namedCredentials(profile, {{appKeyKey(), QStringLiteral("abc123XYZ")}}));
        QVERIFY(!namedCredentials(profile, {{appKeyKey(), QString()}}));
        QCOMPARE(namedCredentials(profile, {{appKeyKey(), QStringLiteral("bad key with spaces")}}).code,
                 QStringLiteral("credential_invalid"));
        QCOMPARE(namedCredentials(profile, {{oauthSessionKey(), QStringLiteral("{}")}}).code,
                 QStringLiteral("credential_invalid"));

        const QJsonObject dirty{
            {"accessToken", QStringLiteral("secret-at")},
            {"refreshToken", QStringLiteral("secret-rt")},
            {"appKey", QStringLiteral("secret-key")},
            {"sessionId", QStringLiteral("sess-1")},
            {"shareUrl", QStringLiteral("https://www.dropbox.com/scl/fi/abc/test.txt?rlkey=secret123&dl=0")},
            {"keep", QStringLiteral("visible")}};
        const auto clean = redactSensitiveTestFields(dirty).toObject();
        QVERIFY(!clean.contains(QStringLiteral("accessToken")));
        QVERIFY(!clean.contains(QStringLiteral("refreshToken")));
        QVERIFY(!clean.contains(QStringLiteral("appKey")));
        QVERIFY(!clean.contains(QStringLiteral("sessionId")));
        QCOMPARE(clean["shareUrl"].toString(), QStringLiteral("https://www.dropbox.com/scl/fi/abc/test.txt"));
        QCOMPARE(clean["keep"].toString(), QStringLiteral("visible"));
    }
};

QTEST_GUILESS_MAIN(DropboxRulesTest)
#include "test_dropbox_rules.moc"
