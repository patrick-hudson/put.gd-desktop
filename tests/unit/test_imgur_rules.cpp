// Imgur: the settings, link, browser and file rules shared by the resident, Settings and the worker.
#include "storage/imgur/ImgurCommon.h"
#include "core/StorageProvider.h"
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
using namespace putgd;
class ImgurRules final : public QObject {
    Q_OBJECT
private slots:
    void settings() {
        QVERIFY(!imgur::validateSettings(imgur::defaults()));
        auto s = imgur::defaults();
        s["account"] = "signedIn"; QVERIFY(!imgur::validateSettings(s));
        s["account"] = "team"; QCOMPARE(imgur::validateSettings(s).details["field"].toString(), QString("account"));
        s = imgur::defaults(); s["browser"] = "safari"; QCOMPARE(imgur::validateSettings(s).details["field"].toString(), QString("browser"));
        s = imgur::defaults(); s["browserPath"] = "relative/chromium"; QCOMPARE(imgur::validateSettings(s).details["field"].toString(), QString("browserPath"));
        // Uploads go to imgur.com's page; only a literal loopback fixture may stand in for it.
        s = imgur::defaults(); s["uploadUrl"] = "https://evil.example/upload"; QCOMPARE(imgur::validateSettings(s).details["field"].toString(), QString("uploadUrl"));
        s["uploadUrl"] = "http://127.0.0.1:8123/upload"; QVERIFY(!imgur::validateSettings(s));
        s["uploadUrl"] = "http://localhost:8123/upload"; QVERIFY(imgur::validateSettings(s));
        s = imgur::defaults(); s["clientId"] = "abc"; QVERIFY(imgur::validateSettings(s));
    }
    void links() {
        const auto s = imgur::defaults();
        QCOMPARE(imgur::acceptedLink("https://i.imgur.com/AbC1234.png", s), QString("https://i.imgur.com/AbC1234.png"));
        QCOMPARE(imgur::imageId("https://i.imgur.com/AbC1234.jpeg"), QString("AbC1234"));
        for (const auto* bad : {"http://i.imgur.com/AbC1234.png", "https://i.imgur.com.evil.net/AbC1234.png", "https://imgur.com/AbC1234",
                                "https://i.imgur.com/AbC1234.png?x=1", "https://i.imgur.com/../x.png", "https://i.imgur.com/AbC1234.webp", "https://u:p@i.imgur.com/AbC1234.png"})
            QVERIFY2(imgur::acceptedLink(bad, s).isEmpty(), bad);
        // A loopback fixture answers on its own address only.
        auto fixture = s; fixture["uploadUrl"] = "http://127.0.0.1:8123/upload";
        QVERIFY(!imgur::acceptedLink("http://127.0.0.1:8123/AbC1234.png", fixture).isEmpty());
        QVERIFY(imgur::acceptedLink("http://127.0.0.1:8123/AbC1234.png", s).isEmpty());
    }
    void browsersAndHosts() {
        QCOMPARE(imgur::kindOf("/usr/bin/chromium"), imgur::Kind::Chromium);
        QCOMPARE(imgur::kindOf("/usr/bin/google-chrome-stable"), imgur::Kind::Chromium);
        QCOMPARE(imgur::kindOf("/usr/bin/firefox-esr"), imgur::Kind::Firefox);
        QCOMPARE(imgur::kindOf("/usr/bin/konqueror"), imgur::Kind::None);
        QCOMPARE(imgur::snapName("/snap/bin/firefox"), QString("firefox"));
        // Ubuntu's /usr/bin/firefox is a shell script that runs the Snap; a real program is no wrapper.
        QTemporaryDir dir;
        QDir().mkpath(dir.filePath("snap"));QDir().mkpath(dir.filePath("usr"));
        const auto file = [&](const QString& name, const QByteArray& text) {
            QFile f(dir.filePath(name)); f.open(QIODevice::WriteOnly); f.write(text); f.close();
            f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner); return f.fileName();
        };
        const auto snapRoot = dir.filePath("snap");
        file("snap/firefox", "#!/bin/sh\n");file("snap/chromium", "#!/bin/sh\n");
        const auto launch = [&](const QString& snap) { return QByteArray("#!/bin/sh\nif ! [ -x ") + (snapRoot + "/" + snap).toUtf8() + " ]; then exit 1; fi\nexec " + (snapRoot + "/" + snap).toUtf8() + " \"$@\"\n"; };
        QCOMPARE(imgur::snapBehindWrapper(file("usr/firefox", launch("firefox")), snapRoot), snapRoot + "/firefox");
        QCOMPARE(imgur::snapBehindWrapper(file("usr/chromium-browser", launch("chromium")), snapRoot), snapRoot + "/chromium");
        // Not a wrapper: another name, a mention without exec, a name that runs another Snap, a missing Snap.
        QVERIFY(imgur::snapBehindWrapper(file("usr/my-tool", launch("firefox")), snapRoot).isEmpty());
        QVERIFY(imgur::snapBehindWrapper(file("usr/firefox", "#!/bin/sh\n# see " + (snapRoot + "/firefox").toUtf8() + "\nexec /opt/other \"$@\"\n"), snapRoot).isEmpty());
        QVERIFY(imgur::snapBehindWrapper(file("usr/firefox", launch("chromium")), snapRoot).isEmpty());
        QVERIFY(imgur::snapBehindWrapper(file("usr/firefox", launch("firefox")), snapRoot) == snapRoot + "/firefox");
        QVERIFY(QFile::remove(snapRoot + "/firefox"));
        QVERIFY(imgur::snapBehindWrapper(file("usr/firefox", launch("firefox")), snapRoot).isEmpty());
        file("snap/firefox", "#!/bin/sh\n");
        // A launcher that falls back to the Snap only sometimes is the launcher, not a wrapper.
        QVERIFY(imgur::snapBehindWrapper(file("usr/firefox", "#!/bin/sh\nif [ -x /opt/firefox/firefox ]; then exec /opt/firefox/firefox \"$@\"; fi\n    exec " + (snapRoot + "/firefox").toUtf8() + " \"$@\"\n"), snapRoot).isEmpty());
        QVERIFY(imgur::snapBehindWrapper(file("usr/firefox", "#!/bin/sh\nexec " + (snapRoot + "/firefox").toUtf8() + " \"$@\"\nexec /opt/firefox/firefox\n"), snapRoot).isEmpty());
        QVERIFY(imgur::snapBehindWrapper("/bin/sh").isEmpty());
        QVERIFY(imgur::allowedHost("api.imgur.com", false) && imgur::allowedHost("imgur.com", false) && imgur::allowedHost("i.imgur.com", false));
        QVERIFY(!imgur::allowedHost("imgur.com.evil.net", false) && !imgur::allowedHost("ads.example.net", false));
        // reCAPTCHA only while a person can see the window.
        QVERIFY(!imgur::allowedHost("www.gstatic.com", false) && imgur::allowedHost("www.gstatic.com", true));
    }
    // What Imgur takes, said before a browser starts: PNG, JPEG, GIF, APNG; 20 MiB still images and
    // 200 MiB GIFs anonymously, 50 and 400 signed in. The provider builds these capabilities.
    void typesAndLimits() {
        ProviderCapabilities caps;
        caps.acceptedTypes = imgur::acceptedTypes();
        caps.maximumObjectBytes = imgur::anonymousGifBytes;
        for (const auto& type : imgur::acceptedTypes()) if (type != "gif") caps.typeMaximumBytes.insert(type, imgur::anonymousImageBytes);
        constexpr qint64 mib = 1024 * 1024;
        QVERIFY(!caps.fileProblem("shot.png", 19 * mib));
        QCOMPARE(caps.fileProblem("shot.png", 21 * mib).code, QString("destination_object_too_large"));
        QVERIFY(!caps.fileProblem("loop.gif", 150 * mib));
        for (const auto* refused : {"clip.webp", "clip.mp4", "notes.txt", "photo.heic", "photo.avif", "scan.tiff"})
            QCOMPARE(caps.fileProblem(refused, 10).code, QString("destination_type_unsupported"));
        QVERIFY(!caps.fileProblem("anim.apng", 10) && !caps.fileProblem("photo.JPEG", 10));
    }
};
QTEST_GUILESS_MAIN(ImgurRules)
#include "test_imgur_rules.moc"
