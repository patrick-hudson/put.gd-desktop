#include "record/Overlays.h"
#include "fixtures/X11DesktopFixture.h"
#include <QApplication>
#include <QComboBox>
#include <QJsonArray>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>

using namespace putgd;
using namespace putgd::record;

// The recording controls bypass the window manager, so another program's window keeps the
// keyboard while they show. Real key presses on a private Xvfb display; not desktop proof.
class RecordingControlsX11Test : public QObject {
    Q_OBJECT
    static ControlBar::Options options() {
        ControlBar::Options o;
        o.targetLabel = "Region";
        o.formats = {"mp4", "webm"};
        o.codecs = {{"mp4", QJsonArray{"h264"}}, {"webm", QJsonArray{"vp9"}}};
        return o;
    }
    static void escape(X11DesktopFixture& other) {
        other.key(0xff1b, true);
        other.key(0xff1b, false);
        other.inputFocus();
        QTest::qWait(150);
    }
private slots:
    void escapeCancelsBeforeRecording() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(QTest::qWaitForWindowExposed(&bar));
        X11DesktopFixture other;
        QCOMPARE(other.inputFocus(), other.window);
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        escape(other);
        QCOMPARE(cancelled.size(), 1);
    }
    void escapeKeepsTheRecordingAtTheQuestionOnly() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(QTest::qWaitForWindowExposed(&bar));
        X11DesktopFixture other;
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        for (const QString state : {"recording", "paused"}) {
            bar.setState(state);
            escape(other);
            QVERIFY(!bar.confirming());
            bar.findChild<QPushButton*>("cancel")->click();
            QVERIFY(bar.confirming());
            escape(other);
            QVERIFY(!bar.confirming());
        }
        QCOMPARE(cancelled.size(), 0);
    }
    void hiddenControlsLeaveEscapeAlone() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(QTest::qWaitForWindowExposed(&bar));
        bar.hide();
        X11DesktopFixture other;
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        escape(other);
        QCOMPARE(cancelled.size(), 0);
    }
    // The key also arrives as an ordinary event when the controls do have the keyboard: one press, one answer.
    void focusedControlsAnswerOnce() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(QTest::qWaitForWindowExposed(&bar));
        X11DesktopFixture other;
        xcb_set_input_focus(other.connection, XCB_INPUT_FOCUS_POINTER_ROOT, xcb_window_t(bar.winId()), XCB_CURRENT_TIME);
        QCOMPARE(other.inputFocus(), xcb_window_t(bar.winId()));
        QTest::qWait(100);
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        escape(other);
        QCOMPARE(cancelled.size(), 1);
    }
    void escapeInTheFormatListOnlyClosesIt() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(QTest::qWaitForWindowExposed(&bar));
        X11DesktopFixture other;
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        bar.findChild<QComboBox*>("format")->showPopup();
        QTRY_VERIFY(QApplication::activePopupWidget());
        QTest::qWait(100);
        escape(other);
        QTRY_VERIFY(!QApplication::activePopupWidget());
        QCOMPARE(cancelled.size(), 0);
        escape(other);
        QCOMPARE(cancelled.size(), 1);
    }
};
QTEST_MAIN(RecordingControlsX11Test)
#include "test_recording_controls_x11.moc"
