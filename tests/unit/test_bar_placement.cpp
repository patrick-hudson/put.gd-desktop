#include "record/BarPlacement.h"
#include "record/SmoothClock.h"
#include "record/Duration.h"
#include "fixtures/Waits.h"
#include "record/Overlays.h"
#include <QApplication>
#include <QCheckBox>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QSignalSpy>
#include <QTimer>
#include <QtTest>
using namespace putgd::record;

// The recording control bar's two silent and costly mistakes: a recording thrown
// away by one click, and a microphone recorded that nobody asked for.
namespace {
ControlBar::Options barOptions() {
    ControlBar::Options options;
    options.targetLabel = QStringLiteral("Region 2560×1438");
    options.formats = {"mp4", "webm", "gif", "webp"};
    options.codecs = QJsonObject{{"mp4", QJsonArray{"h264", "h265"}}, {"webm", QJsonArray{"vp9"}}};
    options.audioSupported = true;
    return options;
}
}

class BarPlacement : public QObject {
    Q_OBJECT
private slots:
    // #1514: the scroll capture's bar goes beside a region that fills most of
    // its screen (here at its left, level with its bottom) before it is put on
    // another monitor, where the pointer would have to cross a screen to reach
    // Stop; it is never inside the captured rectangle.
    void scrollBarStaysBesideALargeRegion() {
        const QList<QRect> screens{QRect(0, 0, 1920, 1080), QRect(1920, 0, 1920, 1080)};
        const QSize bar(470, 56);
        const QRect region(500, 40, 1400, 1020);
        const BarSpot recording = placeBar(bar, region, screens, true, 10);
        QCOMPARE(recording.screen, 1);
        const BarSpot beside = placeBar(bar, region, screens, true, 10, true);
        QCOMPARE(beside.screen, 0);
        QVERIFY(beside.outside && !beside.rect.intersects(region) && screens[0].contains(beside.rect));
        QCOMPARE(beside.rect.right() + 1 + 10, region.left());
        QCOMPARE(beside.rect.bottom(), region.bottom());
        // No room anywhere beside it: another screen.
        const BarSpot full = placeBar(bar, QRect(0, 0, 1900, 1060), screens, true, 10, true);
        QVERIFY(full.outside && full.screen == 1);
        // A region at the left edge of its screen with a monitor to the left:
        // the spot at its right on its own screen, not the one on the neighbour
        // that comes first in the order (CodeRabbit on #1528).
        const QList<QRect> leftNeighbour{QRect(0, 0, 1920, 1080), QRect(-1920, 0, 1920, 1080)};
        const QRect atLeftEdge(0, 0, 800, 1080);
        const BarSpot own = placeBar(QSize(500, 60), atLeftEdge, leftNeighbour, true, 32, true);
        QCOMPARE(own.screen, 0);
        QVERIFY(own.outside && leftNeighbour[0].contains(own.rect) && !own.rect.intersects(atLeftEdge));
        QCOMPARE(own.rect.left(), atLeftEdge.right() + 1 + 32);
    }
    // #1364: what the user asked for decides the microphone. One that is plugged in
    // after the bar opened is offered, never switched on.
    void aMicrophoneIsRecordedOnlyWhenAskedFor() {
        auto options = barOptions();
        options.microphoneUnavailable = "No microphone is connected.";
        ControlBar bar(options, putgd::RecordingConfig{}); bar.show(); QApplication::processEvents();
        auto* microphone = bar.findChild<QCheckBox*>("microphone");
        QVERIFY(microphone);
        QVERIFY(!bar.effectiveMicrophone() && !bar.config().audio.microphone);
        bar.setMicrophone(true, "USB microphone", {});
        QVERIFY(microphone->isEnabled() && !microphone->isChecked());
        QVERIFY(!bar.requestedMicrophone() && !bar.effectiveMicrophone() && !bar.config().audio.microphone);
    }
    // Cancel before Record closes at once; once frames exist one click only asks,
    // and Keep (the focused default) and Escape keep the recording.
    void cancelAsksOnlyOnceRecording() {
        ControlBar bar(barOptions(), putgd::RecordingConfig{});
        QSignalSpy cancelled(&bar, &ControlBar::cancelRequested);
        bar.show();
        auto* cancel = bar.findChild<QPushButton*>("cancel");
        auto* keep = bar.findChild<QPushButton*>("keepRecording");
        auto* discard = bar.findChild<QPushButton*>("discardRecording");
        QVERIFY(cancel && keep && discard);
        cancel->click();
        QCOMPARE(cancelled.size(), 1);
        for (const char* state : {"recording", "paused"}) {
            bar.setState(QString::fromLatin1(state));
            cancel->click();
            QCOMPARE(cancelled.size(), 1);
            QVERIFY(bar.confirming());
            QCOMPARE(bar.focusWidget(),keep);
            QTest::keyClick(&bar, Qt::Key_Escape);
            QVERIFY(!bar.confirming());
            QCOMPARE(cancelled.size(), 1);
        }
        cancel->click();
        keep->click();
        QVERIFY(!bar.confirming());
        QCOMPARE(cancelled.size(), 1);
        cancel->click();
        discard->click();
        QCOMPARE(cancelled.size(), 2);
        // A stop elsewhere drops the question.
        cancel->click();
        bar.setState("stopping");
        QVERIFY(!bar.confirming());
    }
    // #2158: the bar's time counts smoothly between pipeline frames, never goes back, holds while
    // paused and stopping, and ends on the pipeline's time. A 60 fps pipeline whose frames reach
    // the counter 40 ms after capture, read on the bar's ticks (16 ms on Wayland, 100 ms on X11)
    // that wander by a few milliseconds.
    void theTimeCountsSmoothlyAndEndsOnThePipeline_data() {
        QTest::addColumn<qint64>("tick");
        QTest::newRow("wayland") << qint64(16000);
        QTest::newRow("x11") << qint64(100000);
    }
    void theTimeCountsSmoothlyAndEndsOnThePipeline() {
        QFETCH(qint64, tick);
        constexpr qint64 frame = 16667, latency = 40000;
        // A sample is seen up to a tick after its frame passed, so the shown time can trail by that.
        const qint64 near = 2 * frame + tick, stepLimit = tick + tick / 2 + 4000;
        qint64 recorded = 0, frames = 0, now = 0;  // recorded: capture time kept before this run
        qint64 runStart = 0;
        bool recording = false;
        const auto retained = [&] {
            if (!recording) return frames ? frames * frame : 0;
            const qint64 passed = now - runStart < latency ? 0 : (now - runStart - latency) / frame + 1;
            return (frames + passed) * frame;
        };
        SmoothClock clock;
        qint64 shown = 0;
        int step = 0;
        const auto tickFor = [&](qint64 us, auto check) {
            for (const qint64 end = now + us; now < end;) {
                now += tick + (step++ % 5) * 700;
                clock.sample(retained(), now);
                const qint64 next = clock.shown(now);
                QVERIFY2(next >= shown, qPrintable(QStringLiteral("went back at %1 us").arg(now)));
                check(shown, next);
                if (QTest::currentTestFailed()) return;
                shown = next;
            }
        };
        // Before the first frame reaches the pipeline, nothing counts.
        recording = true; runStart = now; clock.run(now);
#define PUTGD_TICK_FOR(...) do { tickFor(__VA_ARGS__); if (QTest::currentTestFailed()) return; } while (false)
        PUTGD_TICK_FOR(latency - 10000, [&](qint64, qint64 next) { if (now - runStart < latency) QCOMPARE(next, qint64(0)); });
        // Recording: each tick moves on by about its own length, and the time stays near the truth.
        PUTGD_TICK_FOR(3000000, [&](qint64 before, qint64 next) {
            QVERIFY2(next - before <= stepLimit, qPrintable(QStringLiteral("jumped %1 us").arg(next - before)));
            if (now - runStart > 600000) QVERIFY2(std::abs(next - retained()) <= near, qPrintable(QStringLiteral("off by %1 us").arg(next - retained())));
        });
        // Paused: the frames still in flight count, then the time holds.
        clock.hold(now);
        frames += (now - runStart) / frame + 1;  // every captured frame arrives
        recorded = frames * frame;
        recording = false;
        PUTGD_TICK_FOR(2000000, [&](qint64, qint64 next) { QCOMPARE(next, recorded); });
        // Resumed: no jump from the paused time, then smooth again.
        recording = true; runStart = now; clock.run(now);
        PUTGD_TICK_FOR(1500000, [&](qint64 before, qint64 next) {
            QVERIFY(next - before <= stepLimit);
            if (now - runStart > 600000) QVERIFY2(std::abs(next - retained()) <= near, qPrintable(QStringLiteral("off by %1 us").arg(next - retained())));
        });
        // A source that stops sending frames stops the count within the stall limit.
        const qint64 stalledAt = retained();
        frames += (now - runStart - latency) / frame + 1;
        recording = false;
        PUTGD_TICK_FOR(5000000, [&](qint64, qint64 next) { QVERIFY(next <= stalledAt + SmoothClock::stallUs + 2 * frame); });
        // Stopping holds; the pipeline's final time is what is shown at the end.
        clock.hold(now);
        const qint64 last = retained() + 2 * frame;
        clock.finish(last);
        QCOMPARE(clock.shown(now + 1000000), last);
    }
    // The bar ticks (60 a second on Wayland, 10 on X11) only while its time is on screen and recording, five times
    // a second while paused, and not at all when hidden or the handle.
    void theTimeTicksOnlyWhileShown() {
        ControlBar bar(barOptions(), putgd::RecordingConfig{});
        qint64 retained = 0;
        bar.setTimeSource([&] { return retained; });
        bar.show();
        QVERIFY(!bar.ticking());
        auto* ticker = bar.findChild<QTimer*>("timeTicker");
        QVERIFY(ticker);
        bar.setState("recording");
        QVERIFY(bar.ticking());
        QCOMPARE(ticker->interval(), QGuiApplication::platformName().startsWith("wayland") ? 16 : 100);
        retained = 1500000;
        PUTGD_TRY_VERIFY(bar.shownUs() >= 1500000);
        bar.setState("paused");
        QCOMPARE(ticker->interval(), 200);
        auto* time = bar.findChild<QLabel*>("time");
        const QString paused = time->text();
        QCOMPARE(paused, durationTextMs(bar.shownUs()));
        retained = bar.shownUs() + 100000;  // a frame still in flight moves a held time forward
        PUTGD_TRY_COMPARE(time->text(), durationTextMs(retained));
        PUTGD_COMPARE_STEADY(time->text(), durationTextMs(retained), 300);
        bar.setState("recording");
        bar.setHandleWhileRecording(true);
        QVERIFY(!bar.ticking());
        bar.setHandleWhileRecording(false);
        QVERIFY(bar.ticking());
        bar.hide();
        QVERIFY(!bar.ticking());
        bar.setRetained(61234567);
        QCOMPARE(bar.shownUs(), qint64(61234567));
        QCOMPARE(time->text(), QStringLiteral("1:01.234"));
    }
    // #2521: region recording dims outside the selected rectangle from ready on,
    // while scroll capture's default showBounds stays undimmed, and hideAll clears
    // every surface and resets the dimmed state.
    void boundsOverlayDimsImmediatelyWhenRequestedAndResetsOnHide() {
        QScreen* screen = QGuiApplication::primaryScreen();
        QVERIFY(screen);
        const QRect screenGeom = screen->geometry();
        const QRect area(screenGeom.x() + 80, screenGeom.y() + 60, std::max(100, screenGeom.width() - 160), std::max(100, screenGeom.height() - 120));
        auto boundsWidgets = [] {
            QList<QWidget*> out;
            for (QWidget* w : QApplication::topLevelWidgets())
                if (w->objectName() == QLatin1String("putgd-record-bounds")) out.append(w);
            return out;
        };
        auto renderPixel = [](QWidget* w) {
            QImage img(std::max(1, std::min(w->width(), 8)), std::max(1, std::min(w->height(), 8)), QImage::Format_ARGB32_Premultiplied);
            img.fill(Qt::transparent);
            w->render(&img, QPoint(), QRegion(0, 0, img.width(), img.height()), QWidget::DrawWindowBackground);
            return img.pixelColor(0, 0);
        };
        BoundsOverlay bounds;
        QVERIFY(!bounds.isDimmed());
        // Ready-state dimmed bounds (recording).
        bounds.showBounds(area, true);
        QVERIFY(bounds.isDimmed());
        QCOMPARE(bounds.rect(), area);
        const auto dimmedWidgets = boundsWidgets();
        QCOMPARE(dimmedWidgets.size(), 12);  // 4 dim strips + 8 ring segments
        int dimStrips = 0;
        for (QWidget* w : dimmedWidgets) {
            QVERIFY(w->isVisible());
            QVERIFY(w->windowFlags().testFlag(Qt::WindowTransparentForInput));
            QVERIFY(!w->geometry().intersects(area));
            if (w->width() > 3 && w->height() > 3) {
                ++dimStrips;
                const QColor c = renderPixel(w);
                QCOMPARE(c.red(), 0);
                QCOMPARE(c.green(), 0);
                QCOMPARE(c.blue(), 0);
                QCOMPARE(c.alpha(), 110);
            }
        }
        QCOMPARE(dimStrips, 4);
        // hideAll removes every overlay surface and resets dimmed_.
        bounds.hideAll();
        QApplication::processEvents();
        QVERIFY(!bounds.isDimmed());
        QVERIFY(bounds.rect().isEmpty());
        QCOMPARE(boundsWidgets().size(), 0);
        // Default showBounds stays undimmed (scroll capture) until setDimmed(true).
        bounds.showBounds(area);
        QVERIFY(!bounds.isDimmed());
        QList<QWidget*> strips;
        for (QWidget* w : boundsWidgets()) {
            if (w->width() > 3 && w->height() > 3) {
                strips.append(w);
                QCOMPARE(renderPixel(w).alpha(), 0);
            }
        }
        QCOMPARE(strips.size(), 4);
        bounds.setDimmed(true);
        QVERIFY(bounds.isDimmed());
        for (QWidget* w : strips) QCOMPARE(renderPixel(w).alpha(), 110);
        bounds.hideAll();
        QApplication::processEvents();
        QCOMPARE(boundsWidgets().size(), 0);
    }
};
QTEST_MAIN(BarPlacement)
#include "test_bar_placement.moc"
