// Imgur: the settings, link, browser and file rules shared by the resident, Settings and the worker.
#include "storage/imgur/ImgurBrowser.h"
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
    // Automatic tries the desktop's default web browser first (mimeapps.list's https handler, the desktop's own
    // list before the shared one), then the usual order; a default put.gd can't drive is said, not used.
    void defaultBrowserGoesFirst() {
        QTemporaryDir dir;
        const auto file = [&](const QString& name, const QByteArray& text) {
            QDir().mkpath(QFileInfo(dir.filePath(name)).absolutePath());
            QFile f(dir.filePath(name)); f.open(QIODevice::WriteOnly); f.write(text); f.close();
            f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner); return f.fileName();
        };
        const auto chromium = file("bin/chromium", "#!/bin/sh\n");
        const auto firefox = file("bin/firefox", "#!/bin/sh\n");
        file("bin/epiphany", "#!/bin/sh\n");
        file("bin/flatpak", "#!/bin/sh\nexit 1\n");  // a flatpak that knows no Firefox
        file("data/applications/chromium.desktop", "[Desktop Entry]\nType=Application\nName=Chromium\nExec=env FOO=1 chromium %U\n");
        file("data/applications/firefox.desktop", "[Desktop Entry]\nType=Application\nName=Firefox\nExec=" + firefox.toUtf8() + " %u\n[Desktop Action new-window]\nExec=other\n");
        file("data/applications/org.gnome.Epiphany.desktop", "[Desktop Entry]\nType=Application\nName=Web\nExec=epiphany %U\n");
        file("data/applications/org.chromium.Chromium.desktop", "[Desktop Entry]\nType=Application\nName=Chromium\nExec=flatpak run org.chromium.Chromium @@u %U @@\nX-Flatpak=org.chromium.Chromium\n");
        QProcessEnvironment env;
        env.insert("HOME", dir.filePath("home"));
        env.insert("PATH", dir.filePath("bin"));
        env.insert("XDG_CONFIG_HOME", dir.filePath("config"));
        env.insert("XDG_CONFIG_DIRS", dir.filePath("etc"));
        env.insert("XDG_DATA_HOME", dir.filePath("data"));
        env.insert("XDG_DATA_DIRS", dir.filePath("none"));
        const auto defaults = [&](const QString& list, const QByteArray& ids) { file(list, "[Default Applications]\nx-scheme-handler/https=" + ids + "\n"); };
        // No default: the usual order, Chromium-family first.
        QCOMPARE(imgur::detect(env).value(0).path, chromium);
        QVERIFY(!imgur::defaultBrowser(env));
        // Firefox is the default (the first listed one that's installed): it goes first, ahead of Chromium.
        defaults("config/mimeapps.list", "missing.desktop;firefox.desktop;");
        auto found = imgur::detect(env);
        QCOMPARE(found.value(0).path, firefox);
        QVERIFY(found.value(0).isDefault);
        QCOMPARE(found.size(), 2);
        QCOMPARE(found.value(1).path, chromium);
        // The desktop's own list wins over the shared one.
        env.insert("XDG_CURRENT_DESKTOP", "KDE");
        defaults("config/kde-mimeapps.list", "chromium.desktop");
        QCOMPARE(imgur::detect(env).value(0).path, chromium);
        QVERIFY(imgur::detect(env).value(0).isDefault);
        // Only a valid entry counts (Type=Application, not Hidden, TryExec and Exec present); the next listed one is
        // the default otherwise. A "-" in a desktop ID can stand for a subfolder. env's options are skipped.
        file("data/applications/gone.desktop", "[Desktop Entry]\nType=Application\nName=Gone\nExec=/nowhere/firefox %u\n");
        file("data/applications/hidden.desktop", "[Desktop Entry]\nType=Application\nName=Hidden\nHidden=true\nExec=firefox %u\n");
        file("data/applications/tryexec.desktop", "[Desktop Entry]\nType=Application\nName=Try\nTryExec=/nowhere/firefox\nExec=firefox %u\n");
        file("data/applications/link.desktop", "[Desktop Entry]\nType=Link\nName=Link\nExec=firefox %u\n");
        defaults("config/kde-mimeapps.list", "gone.desktop;hidden.desktop;tryexec.desktop;link.desktop;firefox.desktop");
        QCOMPARE(imgur::defaultBrowser(env)->desktopId, QString("firefox.desktop"));
        QCOMPARE(imgur::detect(env).value(0).path, firefox);
        file("data/applications/vendor/browser.desktop", "[Desktop Entry]\nType=Application\nName=Vendor\nExec=env -- MOZ_ENABLE_WAYLAND=1 firefox %u\n");
        defaults("config/kde-mimeapps.list", "vendor-browser.desktop");
        QCOMPARE(imgur::defaultBrowser(env)->desktopId, QString("vendor-browser.desktop"));
        QCOMPARE(imgur::detect(env).value(0).path, firefox);
        file("data/applications/vendor-name/web.desktop", "[Desktop Entry]\nType=Application\nName=Dashed\nExec=firefox %u\n");
        defaults("config/kde-mimeapps.list", "vendor-name-web.desktop");
        QCOMPARE(imgur::defaultBrowser(env)->name, QString("Dashed"));
                file("data/applications/unset.desktop", "[Desktop Entry]\nType=Application\nName=Unset\nExec=env -u MOZ_ENABLE_WAYLAND firefox %u\n");
        defaults("config/kde-mimeapps.list", "unset.desktop");
        QCOMPARE(imgur::detect(env).value(0).path, firefox);
        QVERIFY(imgur::detect(env).value(0).isDefault);
        // With no valid Default Applications entry, the Added Associations and then mimeinfo.cache decide, as the
        // desktop itself does (d69: an app that registered itself for https is what links open in).
        defaults("config/kde-mimeapps.list", "gone.desktop");
        file("config/mimeapps.list", "[Default Applications]\n");
        file("data/applications/mimeinfo.cache", "[MIME Cache]\nx-scheme-handler/https=org.gnome.Epiphany.desktop;firefox.desktop;\n");
        QCOMPARE(imgur::defaultBrowser(env)->desktopId, QString("org.gnome.Epiphany.desktop"));
        QVERIFY(!imgur::defaultBrowser(env)->browser);
        file("config/mimeapps.list", "[Added Associations]\nx-scheme-handler/https=firefox.desktop;\n");
        QCOMPARE(imgur::defaultBrowser(env)->desktopId, QString("firefox.desktop"));
        QVERIFY(QFile::remove(dir.filePath("data/applications/mimeinfo.cache")));
        file("config/mimeapps.list", "[Default Applications]\n");
        // A default put.gd can't drive (Epiphany, a Flatpak Chromium) is named and the usual order is used.
        for (const QByteArray id : {"org.gnome.Epiphany.desktop", "org.chromium.Chromium.desktop"}) {
            defaults("config/kde-mimeapps.list", id);
            const auto d = imgur::defaultBrowser(env);
            QVERIFY(d && !d->browser);
            QCOMPARE(d->desktopId, QString::fromUtf8(id));
            QCOMPARE(imgur::detect(env).value(0).path, chromium);
            QVERIFY(!imgur::detect(env).value(0).isDefault);
        }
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
