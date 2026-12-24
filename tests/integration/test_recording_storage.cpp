#include "record/RecordSession.h"
#include "record/ClipExporter.h"
#include "record/Overlays.h"
#include "fixtures/Waits.h"
#include <QDir>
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
#include <atomic>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>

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
#ifdef PUTGD_RECORD_KDE_SCREENCAST
    // #3518: KDE Plasma monitor/desktop recordings (`streamOutput`) must carry
    // the output's physical pixel size (transposed when rotated 90/270 deg) so
    // `RecordSession::finishWayland` sets physical `canvas` and `exportClip`
    // matches `working.mkv` instead of failing with a frame-size mismatch.
    void kdeMonitorPhysicalCanvasExportsWithoutMismatch() {
        auto writeAll = [](int fd, const void* data, size_t len) -> bool {
            const auto* p = static_cast<const uint8_t*>(data);
            while (len > 0) {
                const ssize_t n = ::write(fd, p, len);
                if (n <= 0) return false;
                p += n;
                len -= size_t(n);
            }
            return true;
        };
        auto readAll = [](int fd, void* data, size_t len) -> bool {
            auto* p = static_cast<uint8_t*>(data);
            while (len > 0) {
                const ssize_t n = ::read(fd, p, len);
                if (n <= 0) return false;
                p += n;
                len -= size_t(n);
            }
            return true;
        };
        auto packStr = [](std::vector<uint32_t>& words, const char* text) {
            const uint32_t bytes = uint32_t(std::strlen(text) + 1);
            words.push_back(bytes);
            const size_t nWords = (bytes + 3) / 4;
            const size_t base = words.size();
            words.resize(base + nWords, 0);
            std::memcpy(&words[base], text, bytes);
        };
        auto sendMsg = [&](int fd, uint32_t obj, uint16_t op, const std::vector<uint32_t>& body) {
            std::vector<uint32_t> frame;
            frame.reserve(2 + body.size());
            frame.push_back(obj);
            frame.push_back((uint32_t((2 + body.size()) * 4) << 16) | op);
            frame.insert(frame.end(), body.begin(), body.end());
            return writeAll(fd, frame.data(), frame.size() * sizeof(uint32_t));
        };
        struct MockOutput { QString name; QRect logical; QSize mode; int32_t transform; };
        enum class AfterCreated { None, ChangeResolution, RemoveOutput };
        auto runOutputCase = [&](const std::vector<MockOutput>& outputs, const QString& targetName, bool pointerHidden,
                                 bool expectRegionOp, const QRect& expectedLogical, const QSize& expectedStream,
                                 const QSize& expectedCanvas, const QRect& expectedCrop,
                                 const QString& workingMkv, const QString& exportedMp4,
                                 AfterCreated after = AfterCreated::None) {
            QTemporaryDir runtimeDir(QDir::tempPath() + QStringLiteral("/putgd-wl-XXXXXX"));
            QVERIFY(runtimeDir.isValid());
            const QByteArray sockPath = (runtimeDir.path() + QStringLiteral("/wl-test-0")).toUtf8();
            QVERIFY(sockPath.size() < 100);
            const int listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            QVERIFY(listenFd >= 0);
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            std::memcpy(addr.sun_path, sockPath.constData(), size_t(sockPath.size()) + 1);
            QCOMPARE(::bind(listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
            QCOMPARE(::listen(listenFd, 2), 0);

            std::atomic<bool> stop{false};
            std::atomic<int> gotOp{-1};
            std::atomic<uint32_t> gotPointer{0};
            std::atomic<int32_t> gotRx{0}, gotRy{0};
            std::atomic<uint32_t> gotRw{0}, gotRh{0};
            std::atomic<bool> triggerAfter{false};
            std::thread server([&] {
                while (!stop.load()) {
                    pollfd pfd{listenFd, POLLIN, 0};
                    if (::poll(&pfd, 1, 20) <= 0) continue;
                    const int cfd = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
                    if (cfd < 0) continue;
                    uint32_t regId = 0, xdgMgrId = 0, scId = 0;
                    std::vector<std::tuple<uint32_t, uint32_t, uint32_t, size_t>> boundOuts;  // globalName, wlOutId, xdgOutId, idx
                    bool afterSent = false;
                    while (!stop.load()) {
                        if (after != AfterCreated::None && !afterSent && triggerAfter.load() && !boundOuts.empty()) {
                            afterSent = true;
                            const auto [gName, wlId, xdgId, idx] = boundOuts.front();
                            if (after == AfterCreated::ChangeResolution) {
                                sendMsg(cfd, wlId, 1, {1u, 1280u, 720u, 60000u});
                                if (xdgId) sendMsg(cfd, xdgId, 1, {1280u, 720u});
                                sendMsg(cfd, wlId, 2, {});
                            } else if (after == AfterCreated::RemoveOutput && regId) {
                                sendMsg(cfd, regId, 1, {gName});  // wl_registry::global_remove
                            }
                        }
                        pollfd cp{cfd, POLLIN, 0};
                        if (::poll(&cp, 1, 20) <= 0) continue;
                        uint32_t hdr[2]{};
                        if (!readAll(cfd, hdr, sizeof(hdr))) break;
                        const uint32_t obj = hdr[0];
                        const uint16_t op = uint16_t(hdr[1] & 0xffffu);
                        const uint16_t bytes = uint16_t(hdr[1] >> 16);
                        if (bytes < 8 || (bytes % 4) != 0) break;
                        std::vector<uint32_t> args((bytes - 8) / 4, 0);
                        if (!args.empty() && !readAll(cfd, args.data(), bytes - 8)) break;

                        if (obj == 1 && op == 0 && args.size() >= 1) {  // wl_display::sync
                            sendMsg(cfd, args[0], 0, {1});
                            sendMsg(cfd, 1, 1, {args[0]});
                        } else if (obj == 1 && op == 1 && args.size() >= 1) {  // wl_display::get_registry
                            regId = args[0];
                            auto emitGlobal = [&](uint32_t name, const char* iface, uint32_t ver) {
                                std::vector<uint32_t> b{name};
                                packStr(b, iface);
                                b.push_back(ver);
                                sendMsg(cfd, regId, 0, b);
                            };
                            for (size_t i = 0; i < outputs.size(); ++i)
                                emitGlobal(uint32_t(10 + i), "wl_output", 4);
                            emitGlobal(100, "zxdg_output_manager_v1", 3);
                            emitGlobal(101, "zkde_screencast_unstable_v1", 5);
                        } else if (regId && obj == regId && op == 0 && args.size() >= 4) {  // wl_registry::bind
                            const uint32_t name = args[0];
                            const size_t sw = (args[1] + 3) / 4;
                            if (args.size() < 4 + sw) break;
                            const uint32_t newId = args[3 + sw];
                            if (name >= 10 && name < 10 + outputs.size()) {
                                const size_t idx = name - 10;
                                const auto& o = outputs[idx];
                                boundOuts.push_back({name, newId, 0, idx});
                                std::vector<uint32_t> geom{0, 0, 500, 280, 0};
                                packStr(geom, "TestMake");
                                packStr(geom, "TestModel");
                                geom.push_back(uint32_t(o.transform));
                                sendMsg(cfd, newId, 0, geom);
                                if (o.mode.isValid()) {
                                    sendMsg(cfd, newId, 1, {1u, uint32_t(o.mode.width()), uint32_t(o.mode.height()), 60000u});
                                }
                                std::vector<uint32_t> outName;
                                packStr(outName, o.name.toUtf8().constData());
                                sendMsg(cfd, newId, 4, outName);
                                sendMsg(cfd, newId, 2, {});
                            } else if (name == 100) {
                                xdgMgrId = newId;
                            } else if (name == 101) {
                                scId = newId;
                            }
                        } else if (xdgMgrId && obj == xdgMgrId && op == 1 && args.size() >= 2) {  // get_xdg_output
                            const uint32_t xdgOut = args[0];
                            const uint32_t wlOut = args[1];
                            for (auto& [gName, wlId, xdgId, idx] : boundOuts) {
                                if (wlId != wlOut) continue;
                                xdgId = xdgOut;
                                const auto& o = outputs[idx];
                                sendMsg(cfd, xdgOut, 0, {uint32_t(o.logical.x()), uint32_t(o.logical.y())});
                                sendMsg(cfd, xdgOut, 1, {uint32_t(o.logical.width()), uint32_t(o.logical.height())});
                                std::vector<uint32_t> outName;
                                packStr(outName, o.name.toUtf8().constData());
                                sendMsg(cfd, xdgOut, 3, outName);
                                sendMsg(cfd, xdgOut, 2, {});
                                break;
                            }
                        } else if (scId && obj == scId && op == 0 && args.size() >= 3) {  // stream_output
                            gotOp.store(0);
                            gotPointer.store(args[2]);
                            sendMsg(cfd, args[0], 1, {42u});  // zkde_screencast_stream_unstable_v1::created
                        } else if (scId && obj == scId && op == 4 && args.size() >= 7) {  // stream_region
                            gotOp.store(4);
                            gotRx.store(int32_t(args[1]));
                            gotRy.store(int32_t(args[2]));
                            gotRw.store(args[3]);
                            gotRh.store(args[4]);
                            gotPointer.store(args[6]);
                            sendMsg(cfd, args[0], 1, {42u});  // zkde_screencast_stream_unstable_v1::created
                        }
                    }
                    ::close(cfd);
                }
            });
            auto stopServer = qScopeGuard([&] {
                stop.store(true);
                if (server.joinable()) server.join();
                ::close(listenFd);
            });

            const QByteArray oldRuntime = qgetenv("XDG_RUNTIME_DIR");
            const QByteArray oldWayland = qgetenv("WAYLAND_DISPLAY");
            qputenv("XDG_RUNTIME_DIR", runtimeDir.path().toUtf8());
            qputenv("WAYLAND_DISPLAY", "wl-test-0");
            auto restoreEnv = qScopeGuard([&] {
                if (oldRuntime.isNull()) qunsetenv("XDG_RUNTIME_DIR"); else qputenv("XDG_RUNTIME_DIR", oldRuntime);
                if (oldWayland.isNull()) qunsetenv("WAYLAND_DISPLAY"); else qputenv("WAYLAND_DISPLAY", oldWayland);
            });

            KdeScreencast sc;
            QSignalSpy lostSpy(&sc, &KdeScreencast::lost);
            bool gotStream = false;
            Error scErr;
            KdeScreencast::Stream stream;
            sc.streamOutput(targetName, [&](Error e, KdeScreencast::Stream s) {
                scErr = e;
                stream = s;
                gotStream = true;
            }, pointerHidden);
            QVERIFY(putgd::test::waitFor([&] { return gotStream; }, 3000));
            QVERIFY2(!scErr, qPrintable(scErr.message));
            QCOMPARE(gotOp.load(), expectRegionOp ? 4 : 0);
            QCOMPARE(gotPointer.load(), pointerHidden ? 1u : 2u);
            if (expectRegionOp) {
                QCOMPARE(QRect(gotRx.load(), gotRy.load(), int(gotRw.load()), int(gotRh.load())), expectedLogical);
            }
            QCOMPARE(stream.node, 42u);
            QCOMPARE(stream.logical, expectedLogical);
            QCOMPARE(stream.streamSize, expectedStream);
            QCOMPARE(stream.crop, QRect());
            QCOMPARE(stream.usesOutputStream, !expectRegionOp);

            if (after != AfterCreated::None) {
                triggerAfter.store(true);
                QVERIFY2(putgd::test::waitFor([&] { return lostSpy.count() == 1; }, 3000),
                         "changing or removing the watched output must emit KdeScreencast::lost");
                return;
            }

            RecordSession session;
            session.target_ = {QStringLiteral("monitor"), targetName, {}, {}};
            session.config_.format = QStringLiteral("mp4");
            session.config_.codec = QStringLiteral("h264");
            session.config_.fps = 15;
            session.barHidden_ = true;
            session.capabilities_ = {{"formats", QJsonArray{"mp4"}},
                                     {"codecs", QJsonObject{{"mp4", QJsonArray{"h264"}}}},
                                     {"acquisition", QStringLiteral("kde-screencast")}};
            Error replyError;
            QJsonObject replyResult;
            session.finishWayland(stream.node, -1, stream.logical, stream.logical, QStringLiteral("kde-screencast"),
                                  [&](Error e, QJsonObject r) { replyError = e; replyResult = r; },
                                  stream.streamSize, stream.crop, 0.0, stream.usesOutputStream);
            QVERIFY2(!replyError, qPrintable(replyError.message));
            QCOMPARE(session.resolved_.rect, expectedLogical);
            QCOMPARE(session.resolved_.canvas, expectedCanvas);
            QCOMPARE(session.portalStreamSize_, expectedStream);
            QCOMPARE(session.portalCrop_, expectedCrop);
            QCOMPARE(session.kdeOutputStream_, !expectRegionOp);

            if (!workingMkv.isEmpty()) {
                ExportRequest req;
                req.input = workingMkv;
                req.output = exportedMp4;
                req.config = session.config_;
                req.durationUs = 500000;
                req.canvas = session.resolved_.canvas;
                ExportResult exported;
                std::atomic_bool cancelled{false};
                const Error exportErr = exportClip(req, exported, cancelled);
                QVERIFY2(!exportErr, qPrintable(exportErr.code + ": " + exportErr.message));
                QCOMPARE(exported.size, expectedCanvas);
                QVERIFY(QFileInfo(exportedMp4).size() > 0);
                qint64 probedDur = 0;
                QSize probedSize;
                QVERIFY2(!probeClip(exportedMp4, probedDur, probedSize), "exported clip must probe cleanly");
                QCOMPARE(probedSize, expectedCanvas);
            }
        };

        // Produce one real 640x360 H.264 Matroska working clip (modeling KWin's physical stream).
        QTemporaryDir clipDir;
        QVERIFY(clipDir.isValid());
        const QString mkv = clipDir.filePath(QStringLiteral("working.mkv"));
        QString enc;
        for (const char* name : {"x264enc", "openh264enc", "vah264enc"}) {
            if (GstElementFactory* f = gst_element_factory_find(name)) {
                gst_object_unref(f);
                enc = QString::fromLatin1(name);
                break;
            }
        }
        QVERIFY2(!enc.isEmpty(), "need an H.264 GStreamer encoder to create the test working.mkv");
        const QString pipelineDesc = QStringLiteral(
            "videotestsrc num-buffers=12 ! video/x-raw,width=640,height=360,framerate=15/1 ! videoconvert ! "
            "video/x-raw,format=%1 ! %2 ! h264parse ! matroskamux ! filesink location=\"%3\"")
            .arg(enc == "vah264enc" ? "NV12" : "I420", enc == "x264enc" ? "x264enc speed-preset=ultrafast" : enc, mkv);
        GError* gerr = nullptr;
        GstElement* gen = gst_parse_launch(pipelineDesc.toUtf8().constData(), &gerr);
        QVERIFY2(!gerr && gen, gerr ? gerr->message : "gst_parse_launch failed");
        QVERIFY(gst_element_set_state(gen, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
        GstBus* bus = gst_element_get_bus(gen);
        GstMessage* msg = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        QVERIFY2(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "failed to create synthetic working.mkv");
        if (msg) gst_message_unref(msg);
        gst_object_unref(bus);
        gst_element_set_state(gen, GST_STATE_NULL);
        gst_object_unref(gen);

        // 125% scaled monitor: uses stream_region, logical 512x288 -> physical 640x360, MP4 export succeeds.
        runOutputCase({{QStringLiteral("DP-2"), QRect(0, 0, 512, 288), QSize(640, 360), 0}},
                      QStringLiteral("DP-2"), false, true, QRect(0, 0, 512, 288), QSize(640, 360), QSize(640, 360), QRect(),
                      mkv, clipDir.filePath(QStringLiteral("out_125.mp4")));
        // 150% scaled monitor with pointerHidden=true: uses stream_region with POINTER_HIDDEN (1).
        runOutputCase({{QStringLiteral("DP-2"), QRect(0, 0, 1280, 720), QSize(1920, 1080), 0}},
                      QStringLiteral("DP-2"), true, true, QRect(0, 0, 1280, 720), QSize(1920, 1080), QSize(1920, 1080), QRect(),
                      QString(), QString());
        // 200% scaled monitor: uses stream_region, logical 320x180 -> physical 640x360, MP4 export succeeds.
        runOutputCase({{QStringLiteral("DP-2"), QRect(0, 0, 320, 180), QSize(640, 360), 0}},
                      QStringLiteral("DP-2"), false, true, QRect(0, 0, 320, 180), QSize(640, 360), QSize(640, 360), QRect(),
                      mkv, clipDir.filePath(QStringLiteral("out_200.mp4")));
        // 90-degree rotated output: mode 640x360 + WL_OUTPUT_TRANSFORM_90 (1) -> stream_region physical 360x640.
        runOutputCase({{QStringLiteral("DP-2"), QRect(0, 0, 288, 512), QSize(640, 360), 1}},
                      QStringLiteral("DP-2"), false, true, QRect(0, 0, 288, 512), QSize(360, 640), QSize(360, 640), QRect(),
                      QString(), QString());
        // Second monitor side-by-side at 150%: stream_region requests [1920,0 1280x720] -> physical 1920x1080.
        runOutputCase({
                          {QStringLiteral("DP-1"), QRect(0, 0, 1920, 1080), QSize(1920, 1080), 0},
                          {QStringLiteral("DP-2"), QRect(1920, 0, 1280, 720), QSize(1920, 1080), 0},
                      },
                      QStringLiteral("DP-2"), false, true, QRect(1920, 0, 1280, 720), QSize(1920, 1080), QSize(1920, 1080), QRect(),
                      QString(), QString());
        // Odd physical mode: 641x360 -> stream_region cropped to even 640x360 canvas.
        runOutputCase({{QStringLiteral("DP-2"), QRect(0, 0, 513, 288), QSize(641, 360), 0}},
                      QStringLiteral("DP-2"), false, true, QRect(0, 0, 513, 288), QSize(641, 360), QSize(640, 360), QRect(0, 0, 640, 360),
                      QString(), QString());
        // Fallback cases (#3745): must use stream_output (op 0) and set usesOutputStream / kdeOutputStream_ = true.
        // 1. Overlapping higher-scale mirrored output on v5.
        runOutputCase({
                          {QStringLiteral("DP-1"), QRect(0, 0, 1280, 720), QSize(1280, 720), 0},
                          {QStringLiteral("DP-2"), QRect(0, 0, 1280, 720), QSize(1920, 1080), 0},
                      },
                      QStringLiteral("DP-1"), false, false, QRect(0, 0, 1280, 720), QSize(1280, 720), QSize(1280, 720), QRect(),
                      QString(), QString());
        // 2. Non-exact physical rounding (2560x1440 @ 150% -> logical 1707x960).
        runOutputCase({{QStringLiteral("DP-2"), QRect(0, 0, 1707, 960), QSize(2560, 1440), 0}},
                      QStringLiteral("DP-2"), false, false, QRect(0, 0, 1707, 960), QSize(2560, 1440), QSize(2560, 1440), QRect(),
                      QString(), QString());
        // 3. Unreported mode fallback: empty streamSize -> stream_output, falls back cleanly to logical even size.
        runOutputCase({{QStringLiteral("DP-2"), QRect(0, 0, 640, 360), QSize(), 0}},
                      QStringLiteral("DP-2"), false, false, QRect(0, 0, 640, 360), QSize(), QSize(640, 360), QRect(),
                      QString(), QString());

        // Watched output mid-stream resolution change and output removal both emit KdeScreencast::lost().
        runOutputCase({{QStringLiteral("DP-2"), QRect(0, 0, 1920, 1080), QSize(1920, 1080), 0}},
                      QStringLiteral("DP-2"), false, true, QRect(0, 0, 1920, 1080), QSize(1920, 1080), QSize(1920, 1080), QRect(),
                      QString(), QString(), AfterCreated::ChangeResolution);
        runOutputCase({{QStringLiteral("DP-2"), QRect(0, 0, 1920, 1080), QSize(1920, 1080), 0}},
                      QStringLiteral("DP-2"), false, true, QRect(0, 0, 1920, 1080), QSize(1920, 1080), QSize(1920, 1080), QRect(),
                      QString(), QString(), AfterCreated::RemoveOutput);

        // Region capture falling back to stream_output (plan.useOutput) must also mark usesOutputStream=true.
        {
            QTemporaryDir runtimeDir(QDir::tempPath() + QStringLiteral("/putgd-wl-XXXXXX"));
            QVERIFY(runtimeDir.isValid());
            const QByteArray sockPath = (runtimeDir.path() + QStringLiteral("/wl-reg-fb")).toUtf8();
            const int listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            QVERIFY(listenFd >= 0);
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            std::memcpy(addr.sun_path, sockPath.constData(), size_t(sockPath.size()) + 1);
            QCOMPARE(::bind(listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
            QCOMPARE(::listen(listenFd, 2), 0);
            std::atomic<bool> stop{false};
            std::atomic<int> gotOp{-1};
            std::thread server([&] {
                while (!stop.load()) {
                    pollfd pfd{listenFd, POLLIN, 0};
                    if (::poll(&pfd, 1, 20) <= 0) continue;
                    const int cfd = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
                    if (cfd < 0) continue;
                    uint32_t regId = 0, xdgMgrId = 0, scId = 0;
                    while (!stop.load()) {
                        pollfd cp{cfd, POLLIN, 0};
                        if (::poll(&cp, 1, 20) <= 0) continue;
                        uint32_t hdr[2]{};
                        if (!readAll(cfd, hdr, sizeof(hdr))) break;
                        const uint32_t obj = hdr[0];
                        const uint16_t op = uint16_t(hdr[1] & 0xffffu);
                        const uint16_t bytes = uint16_t(hdr[1] >> 16);
                        if (bytes < 8 || (bytes % 4) != 0) break;
                        std::vector<uint32_t> args((bytes - 8) / 4, 0);
                        if (!args.empty() && !readAll(cfd, args.data(), bytes - 8)) break;
                        if (obj == 1 && op == 0 && args.size() >= 1) {
                            sendMsg(cfd, args[0], 0, {1});
                            sendMsg(cfd, 1, 1, {args[0]});
                        } else if (obj == 1 && op == 1 && args.size() >= 1) {
                            regId = args[0];
                            auto emitGlobal = [&](uint32_t name, const char* iface, uint32_t ver) {
                                std::vector<uint32_t> b{name}; packStr(b, iface); b.push_back(ver);
                                sendMsg(cfd, regId, 0, b);
                            };
                            emitGlobal(10, "wl_output", 4);
                            emitGlobal(100, "zxdg_output_manager_v1", 3);
                            emitGlobal(101, "zkde_screencast_unstable_v1", 5);
                        } else if (regId && obj == regId && op == 0 && args.size() >= 4) {
                            const uint32_t name = args[0];
                            const size_t sw = (args[1] + 3) / 4;
                            if (args.size() < 4 + sw) break;
                            const uint32_t newId = args[3 + sw];
                            if (name == 10) {
                                std::vector<uint32_t> geom{0, 0, 500, 280, 0};
                                packStr(geom, "TestMake"); packStr(geom, "TestModel"); geom.push_back(0u);
                                sendMsg(cfd, newId, 0, geom);
                                sendMsg(cfd, newId, 1, {1u, 1920u, 1080u, 60000u});
                                std::vector<uint32_t> outName; packStr(outName, "DP-2");
                                sendMsg(cfd, newId, 4, outName);
                                sendMsg(cfd, newId, 2, {});
                            } else if (name == 100) xdgMgrId = newId;
                            else if (name == 101) scId = newId;
                        } else if (xdgMgrId && obj == xdgMgrId && op == 1 && args.size() >= 2) {
                            const uint32_t xdgOut = args[0];
                            sendMsg(cfd, xdgOut, 0, {uint32_t(-1097), 0u});
                            sendMsg(cfd, xdgOut, 1, {1280u, 720u});
                            std::vector<uint32_t> outName; packStr(outName, "DP-2");
                            sendMsg(cfd, xdgOut, 3, outName);
                            sendMsg(cfd, xdgOut, 2, {});
                        } else if (scId && obj == scId && op == 0 && args.size() >= 3) {
                            gotOp.store(0);
                            sendMsg(cfd, args[0], 1, {43u});
                        }
                    }
                    ::close(cfd);
                }
            });
            auto stopServer = qScopeGuard([&] { stop.store(true); if (server.joinable()) server.join(); ::close(listenFd); });
            const QByteArray oldRuntime = qgetenv("XDG_RUNTIME_DIR");
            const QByteArray oldWayland = qgetenv("WAYLAND_DISPLAY");
            qputenv("XDG_RUNTIME_DIR", runtimeDir.path().toUtf8());
            qputenv("WAYLAND_DISPLAY", "wl-reg-fb");
            auto restoreEnv = qScopeGuard([&] {
                if (oldRuntime.isNull()) qunsetenv("XDG_RUNTIME_DIR"); else qputenv("XDG_RUNTIME_DIR", oldRuntime);
                if (oldWayland.isNull()) qunsetenv("WAYLAND_DISPLAY"); else qputenv("WAYLAND_DISPLAY", oldWayland);
            });
            KdeScreencast sc;
            bool gotStream = false;
            Error scErr;
            KdeScreencast::Stream stream;
            sc.streamRegion(QRect(-1097, 0, 1280, 720), [&](Error e, KdeScreencast::Stream s) {
                scErr = e; stream = s; gotStream = true;
            }, false, true);
            QVERIFY(putgd::test::waitFor([&] { return gotStream; }, 3000));
            QVERIFY2(!scErr, qPrintable(scErr.message));
            QCOMPARE(gotOp.load(), 0);
            QCOMPARE(stream.usesOutputStream, true);
        }

        // RecordSession::sourceClosed() finishes and preserves a live monitor capture instead of failing or recording nonsense.
        {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            RecordSession session;
            setup(session, dir);
            session.target_ = {QStringLiteral("monitor"), QStringLiteral("DP-2"), {}, {}};
            session.capabilities_ = {{"formats", QJsonArray{"mp4"}}, {"codecs", QJsonObject{{"mp4", QJsonArray{"h264"}}}}};
            session.pipeline_.storageProbe_ = [] { return healthy(); };
            QSignalSpy events(&session, &RecordSession::event);
            const auto started = start(session);
            QVERIFY2(!started, qPrintable(started.message));
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(session.pipeline_.retainedUs() > 500000 && session.pipeline_.fileBytes() > 0, 8000);
            session.sourceClosed();
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(!terminal(events).isEmpty(), 8000);
            const auto stopped = terminal(events);
            QCOMPARE(stopped["event"].toString(), QString("stopped"));
            QCOMPARE(stopped["reason"].toString(), QString("source_lost"));
            QVERIFY(session.phase_ == HelperPhase::Recorded);
            QImage frame;
            QVERIFY(!previewFrame(session.workingClip_, {}, session.config_, 0, 64, session.resolved_.canvas, frame));
            QVERIFY(!frame.isNull());
        }
        // Before Record starts (Ready), sourceClosed() fails cleanly with recording_source_lost.
        {
            RecordSession session;
            session.target_ = {QStringLiteral("monitor"), QStringLiteral("DP-2"), {}, {}};
            session.phase_ = HelperPhase::Ready;
            session.barHidden_ = true;
            QSignalSpy events(&session, &RecordSession::event);
            session.sourceClosed();
            const auto failed = terminal(events);
            QCOMPARE(failed["event"].toString(), QString("failed"));
            QCOMPARE(failed["error"].toObject()["code"].toString(), QString("recording_source_lost"));
        }
    }

    // #3525: a KDE window recording on a fractionally scaled monitor must size its
    // canvas from the hosting output's true scale (wl_output/xdg_output) rather than
    // Qt's integer-ceiling devicePixelRatio (2.0), while keeping portalStreamSize_
    // empty so window resizes still letterbox smoothly without size-mismatch errors.
    void kdeWindowFractionalScaleUsesTrueOutputScale() {
        auto writeAll = [](int fd, const void* data, size_t len) -> bool {
            const auto* p = static_cast<const uint8_t*>(data);
            while (len > 0) {
                const ssize_t n = ::send(fd, p, len, MSG_NOSIGNAL);
                if (n <= 0) return false;
                p += n;
                len -= size_t(n);
            }
            return true;
        };
        auto readAll = [](int fd, void* data, size_t len) -> bool {
            auto* p = static_cast<uint8_t*>(data);
            while (len > 0) {
                const ssize_t n = ::read(fd, p, len);
                if (n <= 0) return false;
                p += n;
                len -= size_t(n);
            }
            return true;
        };
        auto packStr = [](std::vector<uint32_t>& words, const char* text) {
            const uint32_t bytes = uint32_t(std::strlen(text) + 1);
            words.push_back(bytes);
            const size_t nWords = (bytes + 3) / 4;
            const size_t base = words.size();
            words.resize(base + nWords, 0);
            std::memcpy(&words[base], text, bytes);
        };
        auto sendMsg = [&](int fd, uint32_t obj, uint16_t op, const std::vector<uint32_t>& body) {
            std::vector<uint32_t> frame;
            frame.reserve(2 + body.size());
            frame.push_back(obj);
            frame.push_back((uint32_t((2 + body.size()) * 4) << 16) | op);
            frame.insert(frame.end(), body.begin(), body.end());
            return writeAll(fd, frame.data(), frame.size() * sizeof(uint32_t));
        };
        struct MockOutput { QString name; QRect logical; QSize mode; int32_t transform; };
        auto runWindowCase = [&](const std::vector<MockOutput>& outputs, const QRect& windowLogical,
                                 double expectedScale, const QSize& expectedCanvas) {
            QTemporaryDir runtimeDir(QDir::tempPath() + QStringLiteral("/putgd-wl-XXXXXX"));
            QVERIFY(runtimeDir.isValid());
            const QByteArray sockPath = (runtimeDir.path() + QStringLiteral("/wl-win-0")).toUtf8();
            QVERIFY(sockPath.size() < 100);
            const int listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            QVERIFY(listenFd >= 0);
            auto closeListen = qScopeGuard([&] { ::close(listenFd); });
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            std::memcpy(addr.sun_path, sockPath.constData(), size_t(sockPath.size()) + 1);
            QCOMPARE(::bind(listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
            QCOMPARE(::listen(listenFd, 2), 0);

            std::atomic<bool> stop{false};
            std::thread server([&] {
                while (!stop.load()) {
                    pollfd pfd{listenFd, POLLIN, 0};
                    if (::poll(&pfd, 1, 20) <= 0) continue;
                    const int cfd = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
                    if (cfd < 0) continue;
                    uint32_t regId = 0, xdgMgrId = 0, scId = 0;
                    std::vector<std::pair<uint32_t, size_t>> wlOutIds;
                    while (!stop.load()) {
                        pollfd cp{cfd, POLLIN, 0};
                        if (::poll(&cp, 1, 20) <= 0) continue;
                        uint32_t hdr[2]{};
                        if (!readAll(cfd, hdr, sizeof(hdr))) break;
                        const uint32_t obj = hdr[0];
                        const uint16_t op = uint16_t(hdr[1] & 0xffffu);
                        const uint16_t bytes = uint16_t(hdr[1] >> 16);
                        if (bytes < 8 || (bytes % 4) != 0) break;
                        std::vector<uint32_t> args((bytes - 8) / 4, 0);
                        if (!args.empty() && !readAll(cfd, args.data(), bytes - 8)) break;

                        if (obj == 1 && op == 0 && args.size() >= 1) {  // wl_display::sync
                            sendMsg(cfd, args[0], 0, {1});
                            sendMsg(cfd, 1, 1, {args[0]});
                        } else if (obj == 1 && op == 1 && args.size() >= 1) {  // wl_display::get_registry
                            regId = args[0];
                            auto emitGlobal = [&](uint32_t name, const char* iface, uint32_t ver) {
                                std::vector<uint32_t> b{name};
                                packStr(b, iface);
                                b.push_back(ver);
                                sendMsg(cfd, regId, 0, b);
                            };
                            for (size_t i = 0; i < outputs.size(); ++i)
                                emitGlobal(uint32_t(10 + i), "wl_output", 4);
                            emitGlobal(100, "zxdg_output_manager_v1", 3);
                            emitGlobal(101, "zkde_screencast_unstable_v1", 5);
                        } else if (regId && obj == regId && op == 0 && args.size() >= 4) {  // wl_registry::bind
                            const uint32_t name = args[0];
                            const size_t sw = (args[1] + 3) / 4;
                            if (args.size() < 4 + sw) break;
                            const uint32_t newId = args[3 + sw];
                            if (name >= 10 && name < 10 + outputs.size()) {
                                const size_t idx = name - 10;
                                const auto& o = outputs[idx];
                                wlOutIds.push_back({newId, idx});
                                std::vector<uint32_t> geom{0, 0, 500, 280, 0};
                                packStr(geom, "TestMake");
                                packStr(geom, "TestModel");
                                geom.push_back(uint32_t(o.transform));
                                sendMsg(cfd, newId, 0, geom);
                                if (o.mode.isValid())
                                    sendMsg(cfd, newId, 1, {1u, uint32_t(o.mode.width()), uint32_t(o.mode.height()), 60000u});
                                std::vector<uint32_t> outName;
                                packStr(outName, o.name.toUtf8().constData());
                                sendMsg(cfd, newId, 4, outName);
                                sendMsg(cfd, newId, 2, {});
                            } else if (name == 100) {
                                xdgMgrId = newId;
                            } else if (name == 101) {
                                scId = newId;
                            }
                        } else if (xdgMgrId && obj == xdgMgrId && op == 1 && args.size() >= 2) {  // get_xdg_output
                            const uint32_t xdgOut = args[0];
                            const uint32_t wlOut = args[1];
                            for (const auto& [id, idx] : wlOutIds) {
                                if (id != wlOut) continue;
                                const auto& o = outputs[idx];
                                sendMsg(cfd, xdgOut, 0, {uint32_t(o.logical.x()), uint32_t(o.logical.y())});
                                sendMsg(cfd, xdgOut, 1, {uint32_t(o.logical.width()), uint32_t(o.logical.height())});
                                std::vector<uint32_t> outName;
                                packStr(outName, o.name.toUtf8().constData());
                                sendMsg(cfd, xdgOut, 3, outName);
                                sendMsg(cfd, xdgOut, 2, {});
                                break;
                            }
                        } else if (scId && obj == scId && op == 1 && args.size() >= 3) {  // stream_window
                            sendMsg(cfd, args[0], 1, {77u});  // zkde_screencast_stream_unstable_v1::created
                        }
                    }
                    ::close(cfd);
                }
            });
            auto stopServer = qScopeGuard([&] {
                stop.store(true);
                if (server.joinable()) server.join();
            });

            const QByteArray oldRuntime = qgetenv("XDG_RUNTIME_DIR");
            const QByteArray oldWayland = qgetenv("WAYLAND_DISPLAY");
            qputenv("XDG_RUNTIME_DIR", runtimeDir.path().toUtf8());
            qputenv("WAYLAND_DISPLAY", "wl-win-0");
            auto restoreEnv = qScopeGuard([&] {
                if (oldRuntime.isNull()) qunsetenv("XDG_RUNTIME_DIR"); else qputenv("XDG_RUNTIME_DIR", oldRuntime);
                if (oldWayland.isNull()) qunsetenv("WAYLAND_DISPLAY"); else qputenv("WAYLAND_DISPLAY", oldWayland);
            });

            KdeScreencast sc;
            bool gotStream = false;
            Error scErr;
            KdeScreencast::Stream stream;
            sc.streamWindow(QStringLiteral("{win-3525}"), windowLogical, [&](Error e, KdeScreencast::Stream s) {
                scErr = e;
                stream = s;
                gotStream = true;
            });
            QVERIFY(putgd::test::waitFor([&] { return gotStream; }, 3000));
            QVERIFY2(!scErr, qPrintable(scErr.message));
            QCOMPARE(stream.node, 77u);
            QCOMPARE(stream.logical, windowLogical);
            QCOMPARE(stream.scale, expectedScale);
            QVERIFY(!stream.streamSize.isValid());
            QVERIFY(stream.crop.isEmpty());

            RecordSession session;
            session.target_ = {QStringLiteral("window"), QStringLiteral("{win-3525}"), {}, {}};
            session.window_ = {{"title", QStringLiteral("Test Window")}};
            session.config_.format = QStringLiteral("mp4");
            session.config_.codec = QStringLiteral("h264");
            session.config_.fps = 30;
            session.barHidden_ = true;
            session.capabilities_ = {{"formats", QJsonArray{"mp4"}},
                                     {"codecs", QJsonObject{{"mp4", QJsonArray{"h264"}}}},
                                     {"acquisition", QStringLiteral("kde-screencast")}};
            Error replyError;
            QJsonObject replyResult;
            session.finishWayland(stream.node, -1, windowLogical, windowLogical, QStringLiteral("kde-screencast"),
                                  [&](Error e, QJsonObject r) { replyError = e; replyResult = r; },
                                  {}, {}, stream.scale);
            QVERIFY2(!replyError, qPrintable(replyError.message));
            QCOMPARE(session.resolved_.rect, windowLogical);
            QCOMPARE(session.resolved_.canvas, expectedCanvas);
            QVERIFY(!session.portalStreamSize_.isValid());
            QVERIFY(session.portalCrop_.isEmpty());
        };

        // 125% display (issue #3525 exact example): 1536x820 logical -> 1920x1024 physical even (not 3072x1640).
        runWindowCase({{QStringLiteral("DP-2"), QRect(0, 0, 1536, 864), QSize(1920, 1080), 0}},
                      QRect(0, 0, 1536, 820), 1.25, QSize(1920, 1024));
        // 150% display: 800x600 logical -> 1200x900 physical (not 1600x1200).
        runWindowCase({{QStringLiteral("DP-2"), QRect(0, 0, 1280, 720), QSize(1920, 1080), 0}},
                      QRect(100, 50, 800, 600), 1.5, QSize(1200, 900));
        // 175% display: 800x600 logical -> 1400x1050 physical (not 1600x1200).
        runWindowCase({{QStringLiteral("DP-2"), QRect(0, 0, 1097, 617), QSize(1920, 1080), 0}},
                      QRect(50, 50, 800, 600), 1.75, QSize(1400, 1050));
        // 90-degree rotated 125% display: 800x600 logical -> 1000x750 physical.
        runWindowCase({{QStringLiteral("DP-2"), QRect(0, 0, 864, 1536), QSize(1920, 1080), 1}},
                      QRect(20, 100, 800, 600), 1.25, QSize(1000, 750));
        // Multi-monitor (100% + 150%): window on second monitor uses 1.5, not 1.0 or 2.0.
        runWindowCase({
                          {QStringLiteral("DP-1"), QRect(0, 0, 1920, 1080), QSize(1920, 1080), 0},
                          {QStringLiteral("DP-2"), QRect(1920, 0, 1280, 720), QSize(1920, 1080), 0},
                      },
                      QRect(2000, 50, 800, 600), 1.5, QSize(1200, 900));
    }
#endif
};
}
QTEST_MAIN(putgd::record::RecordingStorageContract)
#include "test_recording_storage.moc"
