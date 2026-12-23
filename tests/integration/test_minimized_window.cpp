// A minimised put.gd window comes back when put.gd is asked for it, on a real headless labwc (#3570):
// WLR_BACKENDS=headless WLR_RENDERER=pixman. labwc refuses the activation request that every other desktop goes by,
// because no click is behind it. Which window is in use is read from labwc's own list, never from Qt.
// Skips when labwc (0.9.0 or later, for that list) or Qt's Wayland plugin is not installed.
#include "platform/wayland/ImageCopyCapture.h"
#include "ui/WindowActivation.h"
#include <QApplication>
#include <QDir>
#include <QLibraryInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QVersionNumber>
#include <QWidget>
#include "fixtures/Waits.h"
#include <memory>

using namespace putgd;
namespace {
constexpr auto ours = "putgd-ui";

QString missing(const QString& labwc)
{
    if (labwc.isEmpty()) return "labwc is not installed";
    QProcess version;
    version.setProcessChannelMode(QProcess::MergedChannels);
    version.start(labwc, {"--version"});
    version.waitForFinished(5000);
    const auto match = QRegularExpression("labwc\\s+v?(\\d+\\.\\d+(?:\\.\\d+)?)").match(QString::fromUtf8(version.readAll()));
    if (match.hasMatch() && QVersionNumber::fromString(match.captured(1)) < QVersionNumber(0, 9, 0)) return "labwc is older than 0.9.0";
    const QDir plugins(QLibraryInfo::path(QLibraryInfo::PluginsPath) + "/platforms");
    if (plugins.entryList({"libqwayland*"}, QDir::Files).isEmpty()) return "Qt's Wayland plugin is not installed";
    return {};
}
}

class MinimizedWindowTest : public QObject {
    Q_OBJECT
    std::unique_ptr<ImageCopyCapture> list_;

    // The window in use by labwc's word, as "app ID/title"; empty when there is none.
    QString active() const
    {
        for (const auto& window : list_->toplevels()) if (window.activated) return window.appId + '/' + window.title;
        return {};
    }
    std::unique_ptr<QWidget> shown(const QString& title, const char* appId = ours)
    {
        QGuiApplication::setDesktopFileName(appId);
        auto window = std::make_unique<QWidget>();
        window->setWindowTitle(title);
        window->resize(300, 200);
        window->show();
        const bool came = test::waitFor([&] { return active() == QString(appId) + '/' + title; });
        QGuiApplication::setDesktopFileName(ours);
        return came ? std::move(window) : nullptr;
    }
    bool minimized(QWidget& window, const QString& then = {})
    {
        window.showMinimized();
        return test::waitFor([&] { return active() == then; });
    }
private slots:
    void init() { list_ = std::make_unique<ImageCopyCapture>(); }
    void cleanup() { list_.reset(); }

    void comesBackWhenAskedFor()
    {
        auto window = shown("History");
        QVERIFY(window);
        // Every time, not only the first.
        for (int i = 0; i < 2; ++i) {
            QVERIFY(minimized(*window));
            activateWindow(window.get());
            PUTGD_TRY_COMPARE(active(), QString("putgd-ui/History"));
        }
    }
    void anotherProgramsWindowStaysMinimized()
    {
        auto other = shown("History", "someone.else");
        QVERIFY(other);
        QVERIFY(minimized(*other));
        auto window = shown("History");
        QVERIFY(window);
        QVERIFY(minimized(*window));
        restoreIfMinimized(window.get());
        PUTGD_TRY_COMPARE(active(), QString("putgd-ui/History"));
        // With ours away again nothing else is there: the other one never came back.
        QVERIFY(minimized(*window));
    }
    void aWindowThatIsOnlyCoveredIsLeftToTheDesktop()
    {
        auto covered = shown("History"), used = shown("Settings");
        QVERIFY(covered && used);
        restoreIfMinimized(covered.get());
        PUTGD_COMPARE_STEADY(active(), QString("putgd-ui/Settings"), 500);
    }
    void twoOfTheSameNameStayWhereTheyAre()
    {
        // They get names of their own to be looked at: active() can't tell two of the same name apart either.
        auto one = shown("one"), two = shown("two");
        QVERIFY(one && two);
        QVERIFY(minimized(*two, "putgd-ui/one"));
        QVERIFY(minimized(*one));
        one->setWindowTitle("photo.png");
        two->setWindowTitle("photo.png");
        restoreIfMinimized(two.get());
        test::settle(500);
        one->setWindowTitle("one");
        two->setWindowTitle("two");
        PUTGD_COMPARE_STEADY(active(), QString(), 300);
        // Now that the names differ, it comes back.
        restoreIfMinimized(two.get());
        PUTGD_TRY_COMPARE(active(), QString("putgd-ui/two"));
    }
    void aWindowClosedMeanwhileIsNoProblem()
    {
        auto window = shown("History");
        QVERIFY(window);
        QVERIFY(minimized(*window));
        restoreIfMinimized(window.get());
        window.reset();
        PUTGD_COMPARE_STEADY(active(), QString(), 500);
    }
};

int main(int argc, char** argv)
{
    // Qt needs the compositor before the application exists.
    const auto program = QStandardPaths::findExecutable("labwc");
    if (const auto reason = missing(program); !reason.isEmpty()) {
        qInfo("SKIP: %s", qPrintable(reason));
        return 0;
    }
    QTemporaryDir runtime("/tmp/pgm-XXXXXX"); // mode 0700
    if (!runtime.isValid()) return 1;
    auto environment = QProcessEnvironment::systemEnvironment();
    for (const auto* name : {"WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DISPLAY"}) environment.remove(name);
    environment.insert("XDG_RUNTIME_DIR", runtime.path());
    environment.insert("XDG_CONFIG_HOME", runtime.path());
    environment.insert("WLR_BACKENDS", "headless");
    environment.insert("WLR_RENDERER", "pixman");
    environment.insert("WLR_LIBINPUT_NO_DEVICES", "1");
    QProcess labwc;
    labwc.setProcessEnvironment(environment);
    labwc.setStandardOutputFile(QProcess::nullDevice());
    labwc.setStandardErrorFile(runtime.filePath("labwc.log"));
    labwc.start(program, {"-C", runtime.path()});
    QString socket;
    for (int i = 0; i < 200 && socket.isEmpty() && labwc.state() != QProcess::NotRunning; ++i) {
        labwc.waitForFinished(50);
        for (const auto& name : QDir(runtime.path()).entryList({"wayland-*"}, QDir::System)) if (!name.endsWith(".lock")) socket = name;
    }
    if (socket.isEmpty()) {
        QFile log(runtime.filePath("labwc.log"));
        if (log.open(QIODevice::ReadOnly)) qWarning("labwc did not start: %s", log.readAll().right(2000).constData());
        labwc.kill();
        labwc.waitForFinished(3000);
        return 1;
    }
    qputenv("XDG_RUNTIME_DIR", runtime.path().toUtf8());
    qputenv("WAYLAND_DISPLAY", socket.toUtf8());
    qputenv("QT_QPA_PLATFORM", "wayland");
    qputenv("QT_WAYLAND_DISABLE_WINDOWDECORATION", "1");
    qunsetenv("WAYLAND_SOCKET");
    int result = 1;
    {
        QApplication app(argc, argv);
        app.setQuitOnLastWindowClosed(false);
        MinimizedWindowTest test;
        result = QTest::qExec(&test, argc, argv);
    }
    labwc.terminate();
    if (!labwc.waitForFinished(3000)) { labwc.kill(); labwc.waitForFinished(3000); }
    return result;
}
#include "test_minimized_window.moc"
