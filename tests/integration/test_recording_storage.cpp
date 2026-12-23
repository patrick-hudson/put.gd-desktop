#include "record/RecordSession.h"
#include "record/Overlays.h"
#include "fixtures/Waits.h"
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTest>
#include <QTimer>
#include <poll.h>
#include <unistd.h>

namespace putgd::record {
// Only storage values and prepared target metadata are injected. The production
// start, QTimer poll, budget signal, EOS threads, preview decode and review run.
// A private Xvfb root is the real ximagesrc input; this is not desktop evidence.
class RecordingStorageContract : public QObject {
    Q_OBJECT
    QProcess display_;
    GstElement* pattern_ = nullptr;
    static constexpr qint64 MiB = 1LL << 20;
    static RecordingStorage healthy() { return {1536 * MiB, 1536 * MiB, 1234}; }
    static RecordingStorage low() { return {1180 * MiB, 1536 * MiB, 2345}; }
    // A pipe's write end reports POLLERR once its read end is really closed.
    static bool readerClosed(int writeEnd) { pollfd end{writeEnd, 0, 0}; return ::poll(&end, 1, 0) == 1 && (end.revents & POLLERR); }
    void setup(RecordSession& session, const QTemporaryDir& dir) {
        session.workingClip_ = dir.filePath("working.mkv");
        session.resolved_.rect = QRect(0, 0, 320, 240);
        session.resolved_.canvas = QSize(320, 240);
        session.config_.fps = 15;
        session.config_.format = "mp4";
        session.barHidden_ = true;
    }
    Error start(RecordSession& session) {
        Error result;
        session.begin([&](Error error, QJsonObject) { result = error; });
        return result;
    }
    static QJsonObject terminal(const QSignalSpy& events) {
        for (const auto& args : events) {
            const auto event = args[0].toJsonObject();
            if (event["event"] == "stopped" || event["event"] == "failed") return event;
        }
        return {};
    }
private slots:
    void initTestCase() {
        gst_init(nullptr, nullptr);
        // Xvfb's dynamically allocated /tmp/.X11-unix/X<n> socket is short;
        // this test never opens a putgd session socket or the user's display.
        display_.start("Xvfb", {"-displayfd", "1", "-screen", "0", "640x480x24", "-nolisten", "tcp", "-ac"});
        QVERIFY2(display_.waitForStarted(), qPrintable(display_.errorString()));
        QVERIFY(display_.waitForReadyRead(5000));
        const auto number = display_.readAllStandardOutput().trimmed();
        bool numeric = false; number.toUInt(&numeric); QVERIFY(numeric);
        qputenv("DISPLAY", ":" + number);
        GError* error = nullptr;
        pattern_ = gst_parse_launch("videotestsrc is-live=true pattern=snow ! video/x-raw,width=320,height=240,framerate=15/1 ! videoconvert ! ximagesink", &error);
        QVERIFY2(!error, error ? error->message : "");
        QVERIFY(pattern_);
        QVERIFY(gst_element_set_state(pattern_, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
    }
    void cleanupTestCase() {
        if (pattern_) { gst_element_set_state(pattern_, GST_STATE_NULL); gst_object_unref(pattern_); }
        display_.terminate();
        if (!display_.waitForFinished(3000)) { display_.kill(); display_.waitForFinished(); }
    }
    void pipelineFailureEndsTheShare() {
        QTemporaryDir dir; RecordSession session; setup(session, dir);
        auto& pipeline = session.pipeline_;
        pipeline.storageProbe_ = [] { return healthy(); };
        int share[2]; QCOMPARE(::pipe(share), 0); session.portalFd_ = share[0];
        auto keepWriteEnd = qScopeGuard([&] { ::close(share[1]); });
        QSignalSpy events(&session, &RecordSession::event);
        const auto started = start(session); QVERIFY2(!started, qPrintable(started.message));
        QVERIFY(!readerClosed(share[1]));
        GError* error = g_error_new_literal(GST_STREAM_ERROR, GST_STREAM_ERROR_FAILED, "synthetic media failure");
        gst_element_post_message(pipeline.pipeline_, gst_message_new_error(GST_OBJECT(pipeline.pipeline_), error, "synthetic"));
        g_error_free(error);
        PUTGD_TRY_COMPARE(terminal(events)["event"].toString(), QString("failed"));
        QVERIFY(!pipeline.running()); QCOMPARE(session.portalFd_, -1); QVERIFY(readerClosed(share[1]));
    }
    void automaticStop_data() {
        QTest::addColumn<bool>("paused");
        QTest::addColumn<bool>("byteLimit");
        QTest::addColumn<bool>("diskLow");
        QTest::newRow("recording-disk") << false << false << true;
        QTest::newRow("paused-disk") << true << false << true;
    }
    void automaticStop() {
        QFETCH(bool, paused); QFETCH(bool, byteLimit); QFETCH(bool, diskLow);
        QTemporaryDir dir; QVERIFY(dir.isValid());
        RecordSession session; setup(session, dir);
        session.capabilities_ = {{"formats", QJsonArray{"mp4", "gif"}}, {"codecs", QJsonObject{{"mp4", QJsonArray{"h264"}}}}};
        session.config_.format = "gif";
        session.config_.codec.clear();
        session.reviewOptions_ = {{"limits", QJsonObject{{"animationSeconds", 1}, {"animationEdge", 160}}}};
        auto& pipeline = session.pipeline_;
        RecordingStorage sample = healthy();
        int samples = 0;
        pipeline.storageProbe_ = [&] { ++samples; return sample; };
        QSignalSpy events(&session, &RecordSession::event);
        QSignalSpy budgets(&pipeline, &RecordingPipeline::budgetReached);
        const auto error = start(session); QVERIFY2(!error, qPrintable(error.message));
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(pipeline.retainedUs() > 1200000 && pipeline.fileBytes() > 0 && samples >= 2, 8000);
        QVERIFY(terminal(events).isEmpty());
        if (paused) { QVERIFY(!pipeline.pause()); QVERIFY(pipeline.paused()); }
        // Healthy/recovered space must not stop a recording before the next low
        // sample. This happens through the real timer, not a direct poll call.
        const int before = samples;
        sample.freeBytes = 1200 * MiB;
        PUTGD_TRY_VERIFY(samples > before);
        sample = healthy();
        const int recovered = samples;
        PUTGD_TRY_VERIFY(samples > recovered);
        QVERIFY(terminal(events).isEmpty());
        auto expected = low().toJson(); expected["reason"] = "disk_space";
        // Recover as soon as the budget signal is emitted. Review must retain
        // the triggering numbers, not the later healthy sample.
        connect(&pipeline, &RecordingPipeline::budgetReached, this, [&](const QJsonObject&) { sample = healthy(); });
        sample = diskLow ? low() : healthy();
        if (byteLimit) {
            pipeline.budget_ = pipeline.fileBytes();
            // A fresh timer interval would normally defer sampling. The byte
            // limit must force a refresh and prefer the simultaneous disk cause.
            pipeline.storageClock_.start();
        }
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(!terminal(events).isEmpty(), 8000);
        const auto stopped = terminal(events);
        QCOMPARE(stopped["event"].toString(), QString("stopped"));
        QCOMPARE(stopped["reason"].toString(), QString("budget"));
        QCOMPARE(stopped["stopDetails"].toObject(), diskLow ? expected : QJsonObject{});
        QCOMPARE(budgets.count(), 1);
        QVERIFY(!pipeline.running()); QVERIFY(!pipeline.bus_.isActive());
        QVERIFY(session.phase_ == HelperPhase::Recorded); QVERIFY(session.review_); QVERIFY(session.review_->isVisible());
        // #3085: before anything is edited the review warns of a GIF over the resident's length limit. One over its
        // size limit is made smaller, so nothing is said about that.
        const auto facts = QString::fromUtf8(QJsonDocument(session.review_->inspect()["statusFacts"].toArray()).toJson());
        QVERIFY2(facts.contains("trimToLimit"), qPrintable(facts));
        QVERIFY2(!facts.contains("160 px"), qPrintable(facts));
        QCOMPARE(session.config_.maxEdge, 160);
        QVERIFY(QFileInfo(session.workingClip_).size() > 0);
        QImage frame;
        QVERIFY(!previewFrame(session.workingClip_, {}, session.config_, 0, 64, session.resolved_.canvas, frame));
        QVERIFY(!frame.isNull());
    }
    // #3455: KDE Plasma region recordings keep logical bounds/bar/click mapping
    // while encoding even physical pixels, physical crop margins, and physical
    // GIF/WebP animation edge clamping.
    void kdeRegionPhysicalCanvasAndCrop() {
        auto runCase = [](const QRect& logical, const QSize& streamSize, const QRect& streamCrop,
                          const QSize& expectedCanvas, const QRect& expectedCrop, const QString& format,
                          int animationEdge, std::optional<int> expectedMaxEdge) {
            RecordSession session;
            session.target_ = {QStringLiteral("region"), {}, logical, {}};
            session.config_.format = format;
            session.config_.codec = format == "mp4" ? QStringLiteral("h264") : QString();
            session.config_.clickHighlights = true;
            session.barHidden_ = true;
            session.capabilities_ = {{"formats", QJsonArray{"mp4", "gif", "webp"}},
                                     {"codecs", QJsonObject{{"mp4", QJsonArray{"h264"}}}},
                                     {"acquisition", QStringLiteral("kde-screencast")}};
            Error replyError;
            QJsonObject replyResult;
            session.finishWayland(42, -1, logical, logical, QStringLiteral("kde-screencast"),
                                  [&](Error e, QJsonObject r) { replyError = e; replyResult = r; },
                                  streamSize, streamCrop);
            QVERIFY2(!replyError, qPrintable(replyError.message));
            // Bounds, control bar, and desktop click coordinates stay in logical desktop space.
            QCOMPARE(session.resolved_.rect, logical);
            QCOMPARE(replyResult["rect"].toArray(), QJsonArray({logical.x(), logical.y(), logical.width(), logical.height()}));
            // Encoded canvas and reported size use even physical pixels.
            QCOMPARE(session.resolved_.canvas, expectedCanvas);
            QCOMPARE(replyResult["canvas"].toArray(), QJsonArray({expectedCanvas.width(), expectedCanvas.height()}));
            QCOMPARE(session.portalStreamSize_, streamSize);
            QCOMPARE(session.portalCrop_, expectedCrop);
            QCOMPARE(session.resolved_.layout["stream"].toArray(), QJsonArray({streamSize.width(), streamSize.height()}));
            QVERIFY2(session.targetLabel().contains(QStringLiteral("%1").arg(expectedCanvas.width())),
                     qPrintable(session.targetLabel()));
            if (animationEdge > 0) {
                recording::clampAnimationSize(session.config_, session.resolved_.canvas, {.animationMaxEdge = animationEdge});
                QCOMPARE(session.config_.maxEdge, expectedMaxEdge);
            }
        };
        // 125% aligned region [268,138,886,514] -> stream 1110x645, crop [0,3,1108,642], canvas 1108x642.
        runCase(QRect(268, 138, 886, 514), QSize(1110, 645), QRect(0, 3, 1108, 642),
                QSize(1108, 642), QRect(0, 3, 1108, 642), QStringLiteral("mp4"), 0, std::nullopt);
        // 175% right/bottom edge [796,414,301,203] -> stream 527x359, odd physical 527x355 -> even 526x354.
        runCase(QRect(796, 414, 301, 203), QSize(527, 359), QRect(0, 4, 527, 355),
                QSize(526, 354), QRect(0, 4, 526, 354), QStringLiteral("mp4"), 0, std::nullopt);
        // 200% region 900x600 logical -> 1800x1200 physical: GIF/WebP animationEdge=1280 clamps it!
        runCase(QRect(100, 100, 900, 600), QSize(1800, 1200), QRect(),
                QSize(1800, 1200), QRect(), QStringLiteral("gif"), 1280, 1280);
        runCase(QRect(100, 100, 900, 600), QSize(1800, 1200), QRect(),
                QSize(1800, 1200), QRect(), QStringLiteral("webp"), 1280, 1280);
        // 4K 200% region [60,40,1800,1000] -> 3600x2000 physical, no crop needed.
        runCase(QRect(60, 40, 1800, 1000), QSize(3600, 2000), QRect(),
                QSize(3600, 2000), QRect(), QStringLiteral("mp4"), 0, std::nullopt);
        // Degenerate 1-px physical region is rejected cleanly instead of sending an empty crop.
        {
            RecordSession session;
            session.target_ = {QStringLiteral("region"), {}, QRect(10, 10, 1, 10), {}};
            session.barHidden_ = true;
            Error replyError;
            session.finishWayland(42, -1, QRect(10, 10, 1, 10), QRect(10, 10, 1, 10), QStringLiteral("kde-screencast"),
                                  [&](Error e, QJsonObject) { replyError = e; }, QSize(1, 10), QRect());
            QCOMPARE(replyError.code, QStringLiteral("recording_target"));
        }
    }
};
}
QTEST_MAIN(putgd::record::RecordingStorageContract)
#include "test_recording_storage.moc"
