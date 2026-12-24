#include "record/FrameStallWatch.h"
#include <QTest>

using namespace putgd::record;

class FrameStallWatchTest final : public QObject {
    Q_OBJECT
private slots:
    void stillScreenKeepalivesNeverAlarm() {
        FrameStallWatch watch;
        int fired = 0;
        watch.setCallback([&](const std::optional<FrameStallWatch::Stall>&) { ++fired; });

        qint64 now = 1'000'000'000LL;
        watch.reset(now);
        watch.noteBuffer(now);
        // 12 minutes of 1 s keepalives on a still screen: never alarms.
        for (int sec = 1; sec <= 720; ++sec) {
            now += 1'030'000'000LL;
            watch.noteBuffer(now);
            QVERIFY(!watch.poll(now));
        }
        QCOMPARE(fired, 0);
        QVERIFY(!watch.stalled());
        QVERIFY(!watch.active());
    }

    void pauseAndSuspendExcludeWaitingTime() {
        FrameStallWatch watch;
        QList<std::optional<FrameStallWatch::Stall>> seen;
        watch.setCallback([&](const std::optional<FrameStallWatch::Stall>& s) { seen.append(s); });

        qint64 now = 5'000'000'000LL;
        watch.reset(now);
        watch.noteBuffer(now);

        // Pausing for 30 s with zero buffers must not trigger a stall.
        now += 1'000'000'000LL;
        watch.setPaused(true, now);
        now += 30'000'000'000LL;
        QVERIFY(!watch.poll(now));
        watch.setPaused(false, now);
        QVERIFY(!watch.poll(now));

        // Suspending while reopening a window source also excludes that interval.
        now += 1'000'000'000LL;
        watch.setSuspended(true, now);
        now += 10'000'000'000LL;
        QVERIFY(!watch.poll(now));
        watch.setSuspended(false, now);
        QVERIFY(!watch.poll(now));

        // After resume, a full 5 s silence still fires once.
        now += 4'900'000'000LL;
        QVERIFY(!watch.poll(now));
        now += 200'000'000LL;
        QVERIFY(watch.poll(now));
        QCOMPARE(seen.size(), 1);
        QVERIFY(seen.first().has_value());
        QCOMPARE(seen.first()->reason, QStringLiteral("source_silent"));
    }

    void totalSilenceAlarmsAndClearsWhenBuffersResume() {
        FrameStallWatch watch;
        QList<std::optional<FrameStallWatch::Stall>> seen;
        watch.setCallback([&](const std::optional<FrameStallWatch::Stall>& s) { seen.append(s); });

        qint64 now = 2'000'000'000LL;
        watch.reset(now);
        watch.noteBuffer(now);

        now += 4'900'000'000LL;
        QVERIFY(!watch.poll(now));
        now += 200'000'000LL;
        QVERIFY(watch.poll(now));
        QCOMPARE(seen.size(), 1);
        QVERIFY(seen.first().has_value());
        QCOMPARE(seen.first()->reason, QStringLiteral("source_silent"));
        QVERIFY(watch.active());
        QVERIFY(watch.stalled());

        // Polling again while still silent never fires a second time.
        now += 5'000'000'000LL;
        QVERIFY(!watch.poll(now));
        QCOMPARE(seen.size(), 1);

        // Buffers resume: active warning clears while stalled() stays true for review.
        now += 100'000'000LL;
        watch.noteBuffer(now);
        QVERIFY(!watch.active());
        QVERIFY(watch.stalled());
        QVERIFY(watch.poll(now));
        QCOMPARE(seen.size(), 2);
        QVERIFY(!seen.last().has_value());
        QVERIFY(!watch.poll(now));
    }

    void stoppedWatchDoesNotAlarm() {
        FrameStallWatch watch;
        int fired = 0;
        watch.setCallback([&](const std::optional<FrameStallWatch::Stall>&) { ++fired; });

        qint64 now = 1'000'000'000LL;
        watch.reset(now);
        watch.stop();
        now += 10'000'000'000LL;
        QVERIFY(!watch.poll(now));
        QCOMPARE(fired, 0);
    }
};

QTEST_GUILESS_MAIN(FrameStallWatchTest)
#include "test_frame_stall_watch.moc"
