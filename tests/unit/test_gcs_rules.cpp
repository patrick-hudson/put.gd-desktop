#include "storage/gcs/GcsCommon.h"
#include "storage/gcs/GcsCrypto.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <QUrl>
#include <QUrlQuery>
#include <memory>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>

using namespace putgd;

namespace {
struct RsaKeyPair {
    QString privatePem;
    std::shared_ptr<EVP_PKEY> pkey;
};

RsaKeyPair generateTestRsaKey() {
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr), &EVP_PKEY_CTX_free);
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1 || EVP_PKEY_CTX_set_rsa_keygen_bits(ctx.get(), 2048) != 1)
        qFatal("failed to initialize RSA keygen context");
    EVP_PKEY* raw = nullptr;
    if (EVP_PKEY_keygen(ctx.get(), &raw) != 1 || !raw)
        qFatal("failed to generate RSA test key");
    std::shared_ptr<EVP_PKEY> pkey(raw, &EVP_PKEY_free);

    std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()), &BIO_free);
    if (!bio || PEM_write_bio_PrivateKey(bio.get(), pkey.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1)
        qFatal("failed to serialize RSA private key");
    char* ptr = nullptr;
    const long len = BIO_get_mem_data(bio.get(), &ptr);
    if (!ptr || len <= 0) qFatal("empty RSA private key PEM");
    return {QString::fromLatin1(ptr, qsizetype(len)), std::move(pkey)};
}

bool verifyRs256(EVP_PKEY* pkey, const QByteArray& data, const QByteArray& sig) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!ctx) return false;
    if (EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, pkey) != 1) return false;
    return EVP_DigestVerify(ctx.get(), reinterpret_cast<const unsigned char*>(sig.constData()), size_t(sig.size()),
                            reinterpret_cast<const unsigned char*>(data.constData()), size_t(data.size())) == 1;
}

QByteArray base64UrlDecode(const QByteArray& encoded) {
    QByteArray b = encoded;
    b.replace('-', '+');
    b.replace('_', '/');
    while (b.size() % 4 != 0) b.append('=');
    return QByteArray::fromBase64(b);
}
}

class GcsRulesTest : public QObject {
    Q_OBJECT
private slots:
    void bucketValidationFollowsGcsRules() {
        for (const auto* valid : {"my-bucket", "bucket_123", "gcs.put.gd", "a.b.c", "abc", "012-345_678"}) {
            QVERIFY2(gcs::validBucketName(valid), valid);
        }
        for (const auto* invalid : {"", "ab", "My-Bucket", "-leading", "trailing-", "192.168.1.1",
                                    "goog-bucket", "my-google-bucket", "my-g00gle-bucket",
                                    "bad..dots", "bad.-mix", "bad-.mix", "space in name", "slash/name"}) {
            QVERIFY2(!gcs::validBucketName(invalid), invalid);
        }
        // 64 chars without dots is invalid; 64+ chars with dots (each label <= 63) is valid up to 222.
        QVERIFY(!gcs::validBucketName(QString(64, QLatin1Char('a'))));
        QVERIFY(gcs::validBucketName(QString(60, QLatin1Char('a')) + "." + QString(60, QLatin1Char('b'))));
        QVERIFY(!gcs::validBucketName(QString(64, QLatin1Char('a')) + ".b"));
    }

    void settingsValidationEnforcesPureBounds() {
        auto s = gcs::defaults();
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("bucket"));

        s["bucket"] = "gcs.put.gd";
        QVERIFY(!gcs::validateSettings(s));

        // Link modes: public and signed.
        s["linkMode"] = "signed";
        QVERIFY(!gcs::validateSettings(s));
        s["linkMode"] = "presigned";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("linkMode"));
        s["linkMode"] = "public";

        // Link validity 1..7 days.
        s["linkValidityDays"] = 0;
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("linkValidityDays"));
        s["linkValidityDays"] = 8;
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("linkValidityDays"));
        s["linkValidityDays"] = 7;

        // Public URL base requires HTTPS (or loopback HTTP for fixtures).
        s["publicUrlBase"] = "https://gcs.put.gd";
        QVERIFY(!gcs::validateSettings(s));
        s["publicUrlBase"] = "http://gcs.put.gd";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("publicUrlBase"));
        s["publicUrlBase"] = "https://user:pass@gcs.put.gd";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("publicUrlBase"));
        s["publicUrlBase"] = QJsonValue::Null;

        // API URL allows only official GCS origin (https://storage.googleapis.com) or loopback HTTP fixture.
        s["apiUrl"] = "http://storage.googleapis.com";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("apiUrl"));
        s["apiUrl"] = "https://evil.example.com";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("apiUrl"));
        s["apiUrl"] = "https://storage.googleapis.com:8443";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("apiUrl"));
        s["apiUrl"] = "https://storage.googleapis.com/custom";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("apiUrl"));
        s["apiUrl"] = "https://storage.googleapis.com/";
        QVERIFY(!gcs::validateSettings(s));
        QCOMPARE(gcs::canonicalApiUrl(s), QString("https://storage.googleapis.com"));
        s["apiUrl"] = "HTTPS://STORAGE.GOOGLEAPIS.COM:443/";
        QVERIFY(!gcs::validateSettings(s));
        QCOMPARE(gcs::canonicalApiUrl(s), QString("https://storage.googleapis.com"));
        s["apiUrl"] = "http://127.0.0.1:9999";
        QVERIFY(!gcs::validateSettings(s));
        s["apiUrl"] = "https://storage.googleapis.com";

        // Storage classes.
        for (const auto& sc : gcs::storageClasses()) {
            s["storageClass"] = sc;
            QVERIFY(!gcs::validateSettings(s));
        }
        s["storageClass"] = "GLACIER";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("storageClass"));
        s["storageClass"] = "DEFAULT";

        // Prefix validation (including dot segments that browsers normalize).
        s["objectPrefix"] = "/leading";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("objectPrefix"));
        s["objectPrefix"] = "a//b";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("objectPrefix"));
        s["objectPrefix"] = "a/./b";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("objectPrefix"));
        s["objectPrefix"] = "a/../b";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("objectPrefix"));
        s["objectPrefix"] = "../escape";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("objectPrefix"));
        s["objectPrefix"] = ".well-known/acme-challenge/x";
        QCOMPARE(gcs::validateSettings(s).details["field"].toString(), QString("objectPrefix"));
        s["objectPrefix"] = "captures/2026";
        QVERIFY(!gcs::validateSettings(s));
        QVERIFY(!gcs::validObjectName("a/../b.png"));
        QVERIFY(!gcs::validObjectName("a/./b.png"));
        QVERIFY(gcs::validObjectName("captures/2026/a..b.png"));

        // Diagnostic settings never reveal bucket, prefix, or custom domain.
        s["publicUrlBase"] = "https://gcs.put.gd";
        const auto diag = gcs::diagnosticSettings(s);
        const auto diagJson = QString::fromUtf8(QJsonDocument(diag).toJson(QJsonDocument::Compact));
        QVERIFY(!diagJson.contains("gcs.put.gd"));
        QVERIFY(!diagJson.contains("captures/2026"));
        QVERIFY(diag["bucketSet"].toBool());
        QVERIFY(diag["publicUrlBaseSet"].toBool());
    }

    void objectEncodingAndPublicUrls() {
        auto s = gcs::defaults();
        s["bucket"] = "gcs.put.gd";
        s["objectPrefix"] = "shots/é";
        const auto name = gcs::objectName(s, "a b#?.png");
        QCOMPARE(name, QString("shots/é/a b#?.png"));

        // API segment encodes '/', path encoder keeps '/'.
        QCOMPARE(gcs::rfc3986Encode(name), QString("shots%2F%C3%A9%2Fa%20b%23%3F.png"));
        QCOMPARE(gcs::encodeObjectPath(name), QString("shots/%C3%A9/a%20b%23%3F.png"));

        // Default public URL (no custom domain).
        QCOMPARE(gcs::publicUrl(s, name), QString("https://storage.googleapis.com/gcs.put.gd/shots/%C3%A9/a%20b%23%3F.png"));

        // Custom domain URL.
        s["publicUrlBase"] = "https://gcs.put.gd/";
        QCOMPARE(gcs::publicUrl(s, name), QString("https://gcs.put.gd/shots/%C3%A9/a%20b%23%3F.png"));

        // Signed mode ignores publicUrlBase.
        s["linkMode"] = "signed";
        QCOMPARE(gcs::publicUrl(s, name), QString("https://storage.googleapis.com/gcs.put.gd/shots/%C3%A9/a%20b%23%3F.png"));
    }

    void serviceAccountJsonValidationAndNamedCredentials() {
        const auto kp = generateTestRsaKey();
        const QJsonObject validObj{
            {"type", "service_account"},
            {"client_email", "synthetic@example-project.iam.gserviceaccount.com"},
            {"private_key", kp.privatePem},
            {"token_uri", "https://oauth2.googleapis.com/token"},
        };
        const QString validJson = QString::fromUtf8(QJsonDocument(validObj).toJson(QJsonDocument::Compact));

        Error err;
        const auto parsed = gcs::parseServiceAccountJson(validJson, false, &err);
        QVERIFY2(parsed.has_value(), qPrintable(err.message));
        QCOMPARE(parsed->clientEmail, QString("synthetic@example-project.iam.gserviceaccount.com"));
        QCOMPARE(parsed->tokenUri, QString("https://oauth2.googleapis.com/token"));

        // Disallowed third-party token_uri is refused even when loopback is allowed.
        auto evil = validObj;
        evil["token_uri"] = "https://evil.example.com/token";
        err = {};
        QVERIFY(!gcs::parseServiceAccountJson(QString::fromUtf8(QJsonDocument(evil).toJson()), true, &err));
        QCOMPARE(err.code, QString("credential_invalid"));
        QVERIFY(!err.message.contains("evil.example.com"));

        // Loopback token_uri is refused in production, allowed for loopback test API.
        auto local = validObj;
        local["token_uri"] = "http://127.0.0.1:18080/token";
        QVERIFY(!gcs::parseServiceAccountJson(QString::fromUtf8(QJsonDocument(local).toJson()), false, &err));
        QVERIFY(gcs::parseServiceAccountJson(QString::fromUtf8(QJsonDocument(local).toJson()), true, &err).has_value());

        // Non-service-account JSON is refused.
        auto userCred = validObj;
        userCred["type"] = "authorized_user";
        QVERIFY(!gcs::parseServiceAccountJson(QString::fromUtf8(QJsonDocument(userCred).toJson()), false, &err));

        // namedCredentials contract.
        QJsonObject profile{{"provider", "gcs"}, {"settings", gcs::defaults()}};
        QStringList names;
        QVERIFY(!gcs::namedCredentials(profile, {}, &names));
        QCOMPARE(names, QStringList{gcs::serviceAccountKey()});
        QVERIFY(!gcs::namedCredentials(profile, {{gcs::serviceAccountKey(), validJson}}));
        QCOMPARE(gcs::namedCredentials(profile, {{"other", validJson}}).code, QString("credential_invalid"));
    }

    void oauthJwtIsValidRs256() {
        const auto kp = generateTestRsaKey();
        const gcs::ServiceAccount sa{"synthetic@example-project.iam.gserviceaccount.com", kp.privatePem, "https://oauth2.googleapis.com/token"};
        Error err;
        const QByteArray jwt = gcs::createOAuthJwt(sa, "https://www.googleapis.com/auth/devstorage.read_write", 1700000000, 3600, &err);
        QVERIFY2(!jwt.isEmpty(), qPrintable(err.message));

        const auto parts = jwt.split('.');
        QCOMPARE(parts.size(), 3);
        const auto header = QJsonDocument::fromJson(base64UrlDecode(parts[0])).object();
        const auto claims = QJsonDocument::fromJson(base64UrlDecode(parts[1])).object();
        QCOMPARE(header["alg"].toString(), QString("RS256"));
        QCOMPARE(header["typ"].toString(), QString("JWT"));
        QCOMPARE(claims["iss"].toString(), sa.clientEmail);
        QCOMPARE(claims["aud"].toString(), sa.tokenUri);
        QCOMPARE(claims["scope"].toString(), QString("https://www.googleapis.com/auth/devstorage.read_write"));
        QCOMPARE(qint64(claims["iat"].toDouble()), 1700000000LL);
        QCOMPARE(qint64(claims["exp"].toDouble()), 1700003600LL);

        const QByteArray sig = base64UrlDecode(parts[2]);
        QVERIFY(verifyRs256(kp.pkey.get(), parts[0] + '.' + parts[1], sig));
    }

    void v4SignedUrlMatchesGcsSpecAndVerifiesSignature() {
        const auto kp = generateTestRsaKey();
        gcs::V4SignRequest req;
        req.apiUrl = "https://storage.googleapis.com";
        req.bucket = "example-bucket";
        req.objectName = "folder/cat 1.jpeg";
        req.clientEmail = "example@example-project.iam.gserviceaccount.com";
        req.privateKeyPem = kp.privatePem;
        req.timestampUtc = QDateTime::fromString("2026-12-06T00:00:00Z", Qt::ISODate);
        req.expiresSeconds = 900;

        Error err;
        const auto signedParts = gcs::signV4Url(req, &err);
        QVERIFY2(signedParts.has_value(), qPrintable(err.message));

        // Exact canonical request per Google Cloud Storage V4 Signed URL specification.
        const QString expectedCanonical =
            "GET\n"
            "/example-bucket/folder/cat%201.jpeg\n"
            "X-Goog-Algorithm=GOOG4-RSA-SHA256"
            "&X-Goog-Credential=example%40example-project.iam.gserviceaccount.com%2F20261206%2Fauto%2Fstorage%2Fgoog4_request"
            "&X-Goog-Date=20261206T000000Z"
            "&X-Goog-Expires=900"
            "&X-Goog-SignedHeaders=host\n"
            "host:storage.googleapis.com\n"
            "\n"
            "host\n"
            "UNSIGNED-PAYLOAD";
        QCOMPARE(signedParts->canonicalRequest, expectedCanonical);

        const QString expectedHash = QString::fromLatin1(QCryptographicHash::hash(expectedCanonical.toUtf8(), QCryptographicHash::Sha256).toHex());
        const QString expectedStringToSign =
            "GOOG4-RSA-SHA256\n"
            "20261206T000000Z\n"
            "20261206/auto/storage/goog4_request\n" +
            expectedHash;
        QCOMPARE(signedParts->stringToSign, expectedStringToSign);

        // Verify the hex-encoded RSA-SHA256 signature against our public key.
        const QByteArray rawSig = QByteArray::fromHex(signedParts->signatureHex.toLatin1());
        QVERIFY(verifyRs256(kp.pkey.get(), signedParts->stringToSign.toUtf8(), rawSig));

        // Verify final URL structure.
        QVERIFY(signedParts->signedUrl.startsWith("https://storage.googleapis.com/example-bucket/folder/cat%201.jpeg?"));
        QVERIFY(signedParts->signedUrl.endsWith("&X-Goog-Signature=" + signedParts->signatureHex));
        QCOMPARE(signedParts->expiresAtUtc, req.timestampUtc.addSecs(900));

        // Dotted bucket name uses path-style URL cleanly.
        req.bucket = "gcs.put.gd";
        req.expiresSeconds = 604800; // 7 days max
        const auto dotted = gcs::signV4Url(req, &err);
        QVERIFY(dotted.has_value());
        QVERIFY(dotted->signedUrl.startsWith("https://storage.googleapis.com/gcs.put.gd/"));

        // > 7 days is rejected.
        req.expiresSeconds = 604801;
        QVERIFY(!gcs::signV4Url(req, &err));
    }
};

QTEST_GUILESS_MAIN(GcsRulesTest)
#include "test_gcs_rules.moc"
