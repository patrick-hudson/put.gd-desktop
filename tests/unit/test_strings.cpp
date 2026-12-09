// The string catalog lookup (src/core/Strings.h): where each kind of install finds en.cat,
// that any file it can't trust falls back to the compiled English with one log line, that
// lookups work before QCoreApplication and from static initializers, and that params are
// filled once. Each layout runs a copy of this executable with --child, which never
// creates a QCoreApplication. --child <log folder> then opens a persistent log, as the
// resident does after its first lookups, to show the warning reaches it once.
#include "core/Log.h"
#include "core/Strings.h"
#include "core/StringsList.h"
#include "putgd/strings/core.h"
#include "putgd/strings/editor.h"
#include "putgd/strings/history.h"
#include "putgd/strings/settings.h"
#include "putgd/strings/tray.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QLocale>
#include <QProcess>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <cstdio>
#include <cstring>

namespace strings = putgd::strings;

// Looked up while this file's statics are initialized, before main.
static const QString early = strings::tray::update::title();

namespace {
constexpr auto titleEnglish = "Update available";

int child(const char* logFolder) {
    // Several lookups, to show the failure line is written once, not per lookup.
    const auto title = strings::tray::update::title();
    strings::tray::update::body(QStringLiteral("1"));
    strings::settings::error_log::clear_resolved(2);
    if (logFolder) {
        putgd::logging::open(QString::fromLocal8Bit(logFolder), {}, QStringLiteral("putgd"));
        strings::logCatalogState();
        strings::logCatalogState();
        strings::tray::update::title();
        putgd::logging::close();
    }
    std::printf("state=%s\npath=%s\nearly=%s\ntitle=%s\n", qPrintable(strings::catalogState()), qPrintable(strings::catalogPath()),
                early.toUtf8().constData(), title.toUtf8().constData());
    return 0;
}

// en.cat, parsed just enough to rewrite it: its texts, with the fingerprint kept or changed.
struct Cat {
    QByteArray fingerprint;
    QList<QByteArray> texts;

    static Cat read(const QByteArray& file) {
        Cat cat;
        const auto* data = reinterpret_cast<const uchar*>(file.constData());
        const auto count = qFromLittleEndian<quint32>(data + 12);
        cat.fingerprint = file.mid(16, 32);
        const auto blob = 56 + 4 * (count + 1);
        for (quint32 slot = 0; slot < count; ++slot) {
            const auto start = qFromLittleEndian<quint32>(data + 56 + 4 * slot), end = qFromLittleEndian<quint32>(data + 56 + 4 * (slot + 1));
            cat.texts << file.mid(blob + start, end - start);
        }
        return cat;
    }
    QByteArray write() const {
        QByteArray out("PUTGDSTR");
        const auto put = [&](quint32 value) {
            char bytes[4];
            qToLittleEndian(value, bytes);
            out.append(bytes, 4);
        };
        put(1);
        put(quint32(texts.size()));
        out += fingerprint;
        put(quint32(texts.join().size()));
        put(0);
        quint32 at = 0;
        for (const auto& text : texts) {
            put(at);
            at += quint32(text.size());
        }
        put(at);
        out += texts.join();
        return out + QCryptographicHash::hash(out, QCryptographicHash::Sha256);
    }
};
}

class StringsTest : public QObject {
    Q_OBJECT
public:
    QString beforeApplication;

private:
    QTemporaryDir root_;
    QByteArray built_;
    int titleSlot_ = -1;

    // Copies this executable to <root>/<name>/<bin> and the catalog bytes, if any, to
    // <root>/<name>/<share>/putgd/strings/en.cat, then runs the copy.
    QMap<QString, QString> run(const QString& name, const QString& bin, const QString& share, const QByteArray& catalog,
                               const QString& stringsDir = {}, QByteArray* errors = nullptr, const QString& logFolder = {}) {
        const auto base = root_.filePath(name);
        const auto program = base + "/" + bin + "/test_strings";
        [&] {
            QVERIFY(QDir().mkpath(base + "/" + bin));
            QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), program));
            QVERIFY(QFile::setPermissions(program, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
            if (catalog.isNull()) return;
            QVERIFY(QDir().mkpath(base + "/" + share + "/putgd/strings"));
            QFile file(base + "/" + share + "/putgd/strings/en.cat");
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(catalog), catalog.size());
        }();
        QProcess process;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.remove("PUTGD_STRINGS_DIR");
        // As the resident starts its helpers: their Qt warnings go to stderr, which it collects.
        environment.insert("QT_FORCE_STDERR_LOGGING", "1");
        // The child's fallback warning runs in a static initializer (`early`), and qCWarning
        // builds Qt's logging registry, which reads Qt's dynamically initialized hash seed.
        // ASan's strict_init_order reports any initializer that reads another module's such
        // global, even one already initialized: with an ASan-built Qt (the CI sanitizer image)
        // that fails every fallback row. libQt6Core is a DT_NEEDED library, so the loader
        // runs its initializers before this executable's and the read is safe. The plain
        // check, which strict mode had switched on and is off by default, is kept on: it still
        // reports a global read before its own initializer ran.
        if (environment.contains("ASAN_OPTIONS"))
            environment.insert("ASAN_OPTIONS", environment.value("ASAN_OPTIONS") + ":strict_init_order=0:check_initialization_order=1");
        if (!stringsDir.isEmpty()) environment.insert("PUTGD_STRINGS_DIR", stringsDir);
        process.setProcessEnvironment(environment);
        process.start(program, logFolder.isEmpty() ? QStringList{"--child"} : QStringList{"--child", logFolder});
        const bool finished = process.waitForFinished(30000);
        const auto standardError = process.readAllStandardError();
        if (!finished || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
            // How the copy ended and what it wrote to stderr, such as a sanitizer report:
            // an empty result alone says nothing about why.
            qWarning().noquote() << QStringLiteral("%1: child %2 (exit code %3); its stderr:\n%4")
                                        .arg(name, !finished ? QStringLiteral("did not finish")
                                                             : process.exitStatus() == QProcess::NormalExit ? QStringLiteral("exited")
                                                                                                             : QStringLiteral("crashed"))
                                        .arg(process.exitCode())
                                        .arg(QString::fromLocal8Bit(standardError));
            return {};
        }
        if (errors) *errors = standardError;
        QMap<QString, QString> result;
        for (const auto& line : QString::fromUtf8(process.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts)) {
            result.insert(line.section('=', 0, 0), line.section('=', 1));
        }
        result.insert("base", base);
        return result;
    }
    QByteArray withTitle(const QByteArray& title, bool sameBuild) const {
        auto cat = Cat::read(built_);
        cat.texts[titleSlot_] = title;
        if (!sameBuild) cat.fingerprint[0] = char(cat.fingerprint[0] ^ 1);
        return cat.write();
    }

private slots:
    void initTestCase() {
        QVERIFY(root_.isValid());
        // This build's own en.cat sits in the build tree's share/putgd/strings.
        QCOMPARE(strings::catalogState(), QStringLiteral("loaded"));
        QFile file(strings::catalogPath());
        QVERIFY(file.open(QIODevice::ReadOnly));
        built_ = file.readAll();
        titleSlot_ = int(Cat::read(built_).texts.indexOf(QByteArray(titleEnglish)));
        QVERIFY(titleSlot_ >= 0);
        QCOMPARE(Cat::read(built_).write(), built_);
    }

    void looksUpBeforeTheApplication() {
        QCOMPARE(early, QString::fromUtf8(titleEnglish));
        QCOMPARE(beforeApplication, QString::fromUtf8(titleEnglish));
    }

    void fillsParamsOnce() {
        // A value that looks like a placeholder is copied in, never filled again.
        QCOMPARE(strings::core::save::failed(QStringLiteral("%{reason}"), QStringLiteral("disk %{path} full")),
                 QStringLiteral("Couldn't save %{reason}: disk %{path} full."));
        QCOMPARE(strings::core::failure::coded(QStringLiteral("upload_failed"), QStringLiteral("Try again.")),
                 QStringLiteral("`upload_failed` Try again."));
        QCOMPARE(strings::tray::update::body(QStringLiteral("26.1208.1")),
                 QString::fromUtf8("put.gd 26.1208.1 is available. Download it in Settings → General → Updates."));
        QCOMPARE(strings::core::name::product(), QStringLiteral("put.gd"));
        QCOMPARE(strings::settings::memory::limit(64LL * 1024 * 1024), QStringLiteral("Images waiting to be encoded can use up to 64 MB."));
        // Halves round up; tests/unit/test_strings_tools.py holds the Python and JS labels to the same ties.
        QCOMPARE(strings::detail::size(2304), QStringLiteral("2.3 KB"));
        QCOMPARE(strings::detail::size(10752), QStringLiteral("11 KB"));
        QCOMPARE(strings::detail::size(1053819), QStringLiteral("1.01 MB"));
    }

    void picksEnglishPlurals() {
        QCOMPARE(strings::settings::error_log::clear_resolved(1), QStringLiteral("Clear 1 resolved entry from the error log?"));
        QCOMPARE(strings::settings::error_log::clear_resolved(0), QStringLiteral("Clear 0 resolved entries from the error log?"));
        QCOMPARE(strings::settings::error_log::clear_resolved(1234), QStringLiteral("Clear 1234 resolved entries from the error log?"));
    }

    void groupsNumberParamsTheUsersWay() {
        // A number param prints as QLocale().toString did on nightly: counts a window shows are grouped.
        const QLocale before;
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QCOMPARE(strings::history::window::items(1234), QStringLiteral("1,234 items"));
        QCOMPARE(strings::history::window::items(1), QStringLiteral("1 item"));
        QCOMPARE(strings::history::model::items(1234), QStringLiteral("1,234 items"));
        QCOMPARE(strings::history::window::matching_items(1234), QStringLiteral("1,234 matching items"));
        QCOMPARE(strings::history::window::characters(1234), QStringLiteral("1,234 characters"));
        QCOMPARE(strings::editor::editor_window::word_count(1234), QStringLiteral("1,234 words"));
        QCOMPARE(strings::editor::editor_window::character_count(1234), QStringLiteral("1,234 characters"));
        // int params stay plain digits wherever nightly printed them so.
        QCOMPARE(strings::history::window::codes(1234), QStringLiteral("1234 codes"));
        QCOMPARE(strings::history::window::album_items(1234), QStringLiteral("1234 items"));
        QLocale::setDefault(QLocale(QLocale::German, QLocale::Germany));
        QCOMPARE(strings::history::window::items(1234), QStringLiteral("1.234 items"));
        QLocale::setDefault(before);
    }

    void joinsLists_data() {
        QTest::addColumn<QStringList>("items");
        QTest::addColumn<QString>("both");
        QTest::addColumn<QString>("either");
        QTest::addColumn<QString>("names");
        QTest::addColumn<QString>("chain");
        QTest::newRow("none") << QStringList{} << QString() << QString() << QString() << QString();
        QTest::newRow("one") << QStringList{"a card number"} << QStringLiteral("a card number") << QStringLiteral("a card number")
                             << QStringLiteral("a card number") << QStringLiteral("a card number");
        QTest::newRow("two") << QStringList{"an email address", "a phone number"}
                             << QStringLiteral("an email address and a phone number") << QStringLiteral("an email address or a phone number")
                             << QStringLiteral("an email address, a phone number") << QStringLiteral("an email address and a phone number");
        QTest::newRow("three") << QStringList{"Imgur", "Files", "S3"} << QStringLiteral("Imgur, Files and S3")
                               << QStringLiteral("Imgur, Files or S3") << QStringLiteral("Imgur, Files, S3") << QStringLiteral("Imgur and Files and S3");
        QTest::newRow("four") << QStringList{"1", "2", "3", "4"} << QStringLiteral("1, 2, 3 and 4") << QStringLiteral("1, 2, 3 or 4")
                              << QStringLiteral("1, 2, 3, 4") << QStringLiteral("1 and 2 and 3 and 4");
        // An item is copied in as is, never scanned for placeholders or separators.
        QTest::newRow("verbatim") << QStringList{"%{start}", "a, b"} << QStringLiteral("%{start} and a, b")
                                  << QStringLiteral("%{start} or a, b") << QStringLiteral("%{start}, a, b") << QStringLiteral("%{start} and a, b");
    }
    void joinsLists() {
        QFETCH(QStringList, items);
        QFETCH(QString, both);
        QFETCH(QString, either);
        QFETCH(QString, names);
        QFETCH(QString, chain);
        QCOMPARE(strings::list(items, strings::Conjunction::And), both);
        QCOMPARE(strings::list(items, strings::Conjunction::Or), either);
        QCOMPARE(strings::list(items, strings::Conjunction::None), names);
        QCOMPARE(strings::chained(items, strings::Conjunction::And), chain);
    }
    void findsTheCatalogOfEachLayout_data() {
        QTest::addColumn<QString>("bin");
        QTest::addColumn<QString>("share");
        QTest::newRow("installed") << QString("usr/bin") << QString("usr/share");
        QTest::newRow("helper in lib") << QString("usr/lib/x86_64-linux-gnu/putgd") << QString("usr/share");
        QTest::newRow("helper in libexec") << QString("usr/libexec/putgd/proton") << QString("usr/share");
        QTest::newRow("AppImage mount") << QString(".mount_putgdXy12/usr/bin") << QString(".mount_putgdXy12/usr/share");
    }
    void findsTheCatalogOfEachLayout() {
        QFETCH(QString, bin);
        QFETCH(QString, share);
        // A changed title with this build's fingerprint: what the child prints came from the file.
        const auto result = run(QTest::currentDataTag(), bin, share, withTitle("Update ready", true));
        QCOMPARE(result.value("state"), QStringLiteral("loaded"));
        QCOMPARE(result.value("path"), QDir(result.value("base")).canonicalPath() + "/" + share + "/putgd/strings/en.cat");
        QCOMPARE(result.value("title"), QStringLiteral("Update ready"));
        QCOMPARE(result.value("early"), QStringLiteral("Update ready"));
    }

    void stringsDirOverridesTheInstall() {
        QVERIFY(QDir().mkpath(root_.filePath("override")));
        QFile file(root_.filePath("override/en.cat"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(withTitle("Update from override", true));
        file.close();
        const auto result = run("overridden", "usr/bin", "usr/share", built_, root_.filePath("override"));
        QCOMPARE(result.value("state"), QStringLiteral("loaded"));
        QCOMPARE(result.value("title"), QStringLiteral("Update from override"));
    }

    void fallsBackToEnglish_data() {
        QTest::addColumn<QByteArray>("catalog");
        QTest::addColumn<QString>("state");
        QTest::newRow("missing") << QByteArray() << QString("missing");
        QTest::newRow("empty") << QByteArray("") << QString("truncated");
        QTest::newRow("truncated") << built_.left(built_.size() / 2) << QString("truncated");
        auto flipped = built_;
        // A bit in the title's text: still UTF-8, so only the checksum can tell.
        flipped[built_.indexOf(titleEnglish)] = char(flipped[built_.indexOf(titleEnglish)] ^ 1);
        QTest::newRow("bit flipped") << flipped << QString("bad_checksum");
        QTest::newRow("another build") << withTitle("Update from elsewhere", false) << QString("wrong_build");
        auto version = withTitle(titleEnglish, true);
        version[8] = 2;
        QTest::newRow("newer format") << version << QString("bad_version");
        auto badText = Cat::read(built_);
        badText.texts[titleSlot_] = "Update \xc3\x28";
        QTest::newRow("invalid UTF-8") << badText.write() << QString("bad_utf8");
    }
    void fallsBackToEnglish() {
        QFETCH(QByteArray, catalog);
        QFETCH(QString, state);
        QByteArray errors;
        const auto result = run(QStringLiteral("fallback-") + QTest::currentDataTag(), "usr/bin", "usr/share", catalog, {}, &errors);
        QCOMPARE(result.value("state"), state);
        QCOMPARE(result.value("title"), QString::fromUtf8(titleEnglish));
        QCOMPARE(result.value("early"), QString::fromUtf8(titleEnglish));
        QCOMPARE(int(errors.count("English string catalog not used")), 1);
    }
    // The resident's first lookups run before its log is open (some in static initializers):
    // the warning still reaches the persistent log, once, when the log opens.
    void fallbackReachesTheLogOpenedLater() {
        const auto logs = root_.filePath("fallback-log/logs");
        QByteArray errors;
        const auto result = run(QStringLiteral("fallback-log"), "usr/bin", "usr/share", QByteArray(), {}, &errors, logs);
        QCOMPARE(result.value("state"), QStringLiteral("missing"));
        // Once at the first lookup; the log's handler passes its own record on to stderr too.
        QCOMPARE(int(errors.count("English string catalog not used")), 2);
        QByteArray written;
        for (const auto& name : QDir(logs).entryList({"putgd-*.jsonl"}, QDir::Files)) {
            QFile file(logs + "/" + name);
            QVERIFY(file.open(QIODevice::ReadOnly));
            written += file.readAll();
        }
        QCOMPARE(int(written.count("English string catalog not used")), 1);
    }
};

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--child") == 0) return child(argc > 2 ? argv[2] : nullptr);
    const auto beforeApplication = strings::tray::update::title();
    QCoreApplication application(argc, argv);
    StringsTest test;
    test.beforeApplication = beforeApplication;
    return QTest::qExec(&test, argc, argv);
}

#include "test_strings.moc"
