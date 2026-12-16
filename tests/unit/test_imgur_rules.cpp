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
        // A Flatpak browser counts only with network access, as `flatpak info` reports it with every override applied,
        // and runs from the installation flatpak names. Chromium-family ones come first, as on PATH.
        const auto fakeFlatpak = [&](const QByteArray& installation, const QByteArray& shared, const QList<QByteArray>& ids = {"org.mozilla.firefox"}) {
            QByteArray script = "#!/bin/sh\ncase \"$*\" in\n";
            for (const auto& id : ids)
                script += "\"info " + id + "\") printf 'Ref: app/" + id + "/x86_64/stable\\nInstallation: " + installation + "\\n' ;;\n"
                    "\"info --show-permissions " + id + "\") printf '[Context]\\nshared=" + shared + "\\nsockets=wayland;\\n' ;;\n"
                    "\"info --show-location " + id + "\") printf '" + dir.filePath("inst").toUtf8() + "/app/" + id + "/x86_64/stable/abc123\\n' ;;\n";
            return file("usr/flatpak", script + "*) exit 1 ;;\nesac\n");
        };
        const auto env = QProcessEnvironment::systemEnvironment();
        auto found = imgur::flatpakBrowsers(fakeFlatpak("user", "ipc;network;"), env);
        QCOMPARE(found.size(), 1);
        QCOMPARE(found.first().flatpak, QString("org.mozilla.firefox"));
        QCOMPARE(found.first().kind, imgur::Kind::Firefox);
        QVERIFY(found.first().sandboxed());
        QCOMPARE(imgur::flatpakRunArguments(found.first()), (QStringList{"run", "--user", "org.mozilla.firefox"}));
        found = imgur::flatpakBrowsers(fakeFlatpak("system", "network;"), env);
        QCOMPARE(imgur::flatpakRunArguments(found.value(0)), (QStringList{"run", "--system", "org.mozilla.firefox"}));
        found = imgur::flatpakBrowsers(fakeFlatpak("system (extra)", "network;"), env);
        QCOMPARE(imgur::flatpakRunArguments(found.value(0)), (QStringList{"run", "--installation=extra", "org.mozilla.firefox"}));
        QVERIFY(imgur::flatpakBrowsers(fakeFlatpak("user", "ipc;"), env).isEmpty());
        QVERIFY(imgur::flatpakBrowsers(file("usr/flatpak", "#!/bin/sh\nexit 1\n"), env).isEmpty());
        QVERIFY(imgur::flatpakBrowsers({}, env).isEmpty());
        // Chromium-family Flatpaks, driven over the same pipe as a native Chromium, ahead of Firefox; an unknown app isn't listed.
        // Each is shown and saved as its exported launcher, which choose() turns back into the Flatpak.
        const QList<QByteArray> all{"org.mozilla.firefox", "org.example.Browser", "com.vivaldi.Vivaldi", "com.microsoft.Edge", "com.brave.Browser", "com.google.Chrome", "org.chromium.Chromium"};
        const auto everything = fakeFlatpak("user", "network;", all);
        QDir().mkpath(dir.filePath("inst/exports/bin"));
        for (const auto& id : all) file("inst/exports/bin/" + QString::fromUtf8(id), "#!/bin/sh\n");
        found = imgur::flatpakBrowsers(everything, env);
        QStringList ids, names;
        for (const auto& b : std::as_const(found)) { ids.append(b.flatpak); names.append(b.name); }
        QCOMPARE(ids, (QStringList{"org.chromium.Chromium", "com.google.Chrome", "com.brave.Browser", "com.microsoft.Edge", "com.vivaldi.Vivaldi", "org.mozilla.firefox"}));
        QCOMPARE(names, (QStringList{"chromium", "google-chrome", "brave-browser", "microsoft-edge", "vivaldi", "firefox"}));
        QCOMPARE(found.value(0).kind, imgur::Kind::Chromium);
        QCOMPARE(found.value(5).kind, imgur::Kind::Firefox);
        QCOMPARE(imgur::flatpakRunArguments(found.value(1)), (QStringList{"run", "--user", "com.google.Chrome"}));
        QCOMPARE(found.value(0).path, everything);
        QCOMPARE(found.value(0).launcher, dir.filePath("inst/exports/bin/org.chromium.Chromium"));
        QCOMPARE(found.value(0).toJson().value("path").toString(), dir.filePath("inst/exports/bin/org.chromium.Chromium"));
        {
            auto chooser = env;
            QDir().mkpath(dir.filePath("chooser"));
            QFile::remove(dir.filePath("chooser/flatpak"));
            QVERIFY(QFile::copy(everything, dir.filePath("chooser/flatpak")));
            chooser.insert("PATH", dir.filePath("chooser"));
            Error error;
            auto chosen = imgur::choose({{"browser", "chromium"}, {"browserPath", dir.filePath("inst/exports/bin/com.brave.Browser")}}, chooser, error);
            QVERIFY(!error);
            QCOMPARE(chosen.flatpak, QString("com.brave.Browser"));
            QCOMPARE(chosen.kind, imgur::Kind::Chromium);
            chosen = imgur::choose({{"browser", "chromium"}, {"browserPath", dir.filePath("inst/exports/bin/org.example.Browser")}}, chooser, error);
            QCOMPARE(error.code, QString("imgur_browser_missing"));
        }
        // No launcher where flatpak says the app is: the browser still runs, but it reports no path to save, never the
        // flatpak program, which choose() would take for a native browser.
        QFile::remove(dir.filePath("inst/exports/bin/org.chromium.Chromium"));
        const auto bare = imgur::flatpakBrowsers(everything, env).value(0);
        QVERIFY(bare.launcher.isEmpty());
        QCOMPARE(bare.flatpak, QString("org.chromium.Chromium"));
        QVERIFY(bare.toJson().value("path").toString().isEmpty());
        // Sign-out finds a Flatpak browser's sign-in in its own folder, and only a supported Flatpak's; a link there is never deleted.
        auto home = env; home.insert("HOME", dir.filePath("home")); home.insert("XDG_DATA_HOME", dir.filePath("home/.local/share"));
        QDir().mkpath(dir.filePath("home/.var/app/org.mozilla.firefox/putgd/imgur/dest-1"));
        QDir().mkpath(dir.filePath("home/.var/app/org.chromium.Chromium/putgd/imgur/dest-1"));
        QDir().mkpath(dir.filePath("home/.var/app/org.example.Other/putgd/imgur/dest-1"));
        QCOMPARE(imgur::signInProfiles("dest-1", home), (QStringList{dir.filePath("home/.var/app/org.chromium.Chromium/putgd/imgur/dest-1"),
                                                                    dir.filePath("home/.var/app/org.mozilla.firefox/putgd/imgur/dest-1")}));
        QDir().mkpath(dir.filePath("elsewhere/dest-2"));
        QDir().mkpath(dir.filePath("home/.var/app/org.mozilla.firefox/putgd/imgur"));
        QVERIFY(QFile::link(dir.filePath("elsewhere/dest-2"), dir.filePath("home/.var/app/org.mozilla.firefox/putgd/imgur/dest-2")));
        QStringList linked;
        QVERIFY(imgur::signInProfiles("dest-2", home, &linked).isEmpty());
        QCOMPARE(linked, QStringList{dir.filePath("home/.var/app/org.mozilla.firefox/putgd/imgur/dest-2")});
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
        // A default put.gd can't drive (Epiphany, a Flatpak flatpak doesn't report) is named and the usual order is used.
        for (const QByteArray id : {"org.gnome.Epiphany.desktop", "org.chromium.Chromium.desktop"}) {
            defaults("config/kde-mimeapps.list", id);
            const auto d = imgur::defaultBrowser(env);
            QVERIFY(d && !d->browser);
            QCOMPARE(d->desktopId, QString::fromUtf8(id));
            QCOMPARE(imgur::detect(env).value(0).path, chromium);
            QVERIFY(!imgur::detect(env).value(0).isDefault);
        }
        // Firefox from Flathub as the default resolves to the Flatpak, started the way flatpak names it.
        file("bin/flatpak", "#!/bin/sh\ncase \"$*\" in\n"
            "\"info org.mozilla.firefox\") printf 'Installation: system\\n' ;;\n"
            "\"info --show-permissions org.mozilla.firefox\") printf '[Context]\\nshared=network;ipc;\\n' ;;\n"
            "*) exit 1 ;;\nesac\n");
        file("data/applications/org.mozilla.firefox.desktop", "[Desktop Entry]\nType=Application\nName=Firefox\nExec=flatpak run --branch=stable --arch=x86_64 --command=firefox --file-forwarding org.mozilla.firefox @@u %u @@\nX-Flatpak=org.mozilla.firefox\n");
        defaults("config/kde-mimeapps.list", "org.mozilla.firefox.desktop");
        found = imgur::detect(env);
        QCOMPARE(found.value(0).flatpak, QString("org.mozilla.firefox"));
        QVERIFY(found.value(0).isDefault);
        QCOMPARE(imgur::flatpakRunArguments(found.value(0)), (QStringList{"run", "--system", "org.mozilla.firefox"}));
        QCOMPARE(std::count_if(found.cbegin(), found.cend(), [](const imgur::Browser& b) { return !b.flatpak.isEmpty(); }), 1);
        // Chromium from Flathub as the default, once flatpak reports it with network access: the Flatpak, driven like Chromium.
        file("bin/flatpak", "#!/bin/sh\ncase \"$*\" in\n"
            "\"info org.chromium.Chromium\") printf 'Installation: user\\n' ;;\n"
            "\"info --show-permissions org.chromium.Chromium\") printf '[Context]\\nshared=network;ipc;\\n' ;;\n"
            "*) exit 1 ;;\nesac\n");
        defaults("config/kde-mimeapps.list", "org.chromium.Chromium.desktop");
        found = imgur::detect(env);
        QCOMPARE(found.value(0).flatpak, QString("org.chromium.Chromium"));
        QCOMPARE(found.value(0).kind, imgur::Kind::Chromium);
        QVERIFY(found.value(0).isDefault);
        QCOMPARE(imgur::flatpakRunArguments(found.value(0)), (QStringList{"run", "--user", "org.chromium.Chromium"}));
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
