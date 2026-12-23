#include "record/Overlays.h"
#include "fixtures/Waits.h"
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
    }
private slots:
    void escapeCancelsBeforeRecording() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(putgd::test::waitForWindowExposed(&bar));
        X11DesktopFixture other;
        QCOMPARE(other.inputFocus(), other.window);
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        escape(other);
        PUTGD_TRY_COMPARE(cancelled.size(), 1);
    }
    void escapeKeepsTheRecordingAtTheQuestionOnly() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(putgd::test::waitForWindowExposed(&bar));
        X11DesktopFixture other;
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        for (const QString state : {"recording", "paused"}) {
            bar.setState(state);
            escape(other);
            PUTGD_VERIFY_STEADY(!bar.confirming(), 150);
            bar.findChild<QPushButton*>("cancel")->click();
            QVERIFY(bar.confirming());
            escape(other);
            PUTGD_TRY_VERIFY(!bar.confirming());
        }
        QCOMPARE(cancelled.size(), 0);
    }
    void hiddenControlsLeaveEscapeAlone() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(putgd::test::waitForWindowExposed(&bar));
        bar.hide();
        X11DesktopFixture other;
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        escape(other);
        PUTGD_COMPARE_STEADY(cancelled.size(), 0, 150);
    }
    // The key also arrives as an ordinary event when the controls do have the keyboard: one press, one answer.
    void focusedControlsAnswerOnce() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(putgd::test::waitForWindowExposed(&bar));
        X11DesktopFixture other;
        xcb_set_input_focus(other.connection, XCB_INPUT_FOCUS_POINTER_ROOT, xcb_window_t(bar.winId()), XCB_CURRENT_TIME);
        QCOMPARE(other.inputFocus(), xcb_window_t(bar.winId()));
        putgd::test::settle(100);
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        escape(other);
        PUTGD_TRY_COMPARE(cancelled.size(), 1);
        PUTGD_COMPARE_STEADY(cancelled.size(), 1, 150);
    }
    void escapeInTheFormatListOnlyClosesIt() {
        ControlBar bar(options(), RecordingConfig{});
        bar.show();
        QVERIFY(putgd::test::waitForWindowExposed(&bar));
        X11DesktopFixture other;
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        bar.findChild<QComboBox*>("format")->showPopup();
        PUTGD_TRY_VERIFY(QApplication::activePopupWidget());
        putgd::test::settle(100);
        escape(other);
        PUTGD_TRY_VERIFY(!QApplication::activePopupWidget());
        PUTGD_COMPARE_STEADY(cancelled.size(), 0, 150);
        escape(other);
        PUTGD_TRY_COMPARE(cancelled.size(), 1);
    }
};
QTEST_MAIN(RecordingControlsX11Test)
#include "test_recording_controls_x11.moc"
