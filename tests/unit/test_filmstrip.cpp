#include "record/Filmstrip.h"
#include "record/ClipExporter.h"
#include "record/VaapiFrames.h"
#include <QDir>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QtTest>
#include "fixtures/GopClip.h"
#include "fixtures/Waits.h"
#include <algorithm>
extern "C" {
#include <libavutil/opt.h>
}
using namespace putgd;
using namespace putgd::record;

// #1613: the review filmstrip's thumbnail worker and skim-frame decoder, on
// the GOP clip (tests/fixtures/GopClip.h): a keyframe tile and the exact frame
// in the same GOP differ visibly.
namespace {
constexpr int fps = test::gopclip::fps, gop = test::gopclip::gop, width = 128, height = 72;
constexpr qint64 second = 1'000'000;
using test::gopclip::grayOf;
using test::gopclip::levelOf;
bool writeGopClip(const QString& path, int seconds) { return test::gopclip::write(path, seconds, width, height); }
// Writes an H.264 GOP clip with the same per-frame luma ramp as GopClip so
// real VA-API/NVDEC hardware decoders run on GPU hosts.
bool writeH264GopClip(const QString& path, int seconds, int w, int h) {
    const AVCodec* codec = avcodec_find_encoder_by_name("libx264");
    if (!codec) codec = avcodec_find_encoder_by_name("libopenh264");
    if (!codec) return false;
    AVFormatContext* out = nullptr;
    if (avformat_alloc_output_context2(&out, nullptr, "matroska", QFile::encodeName(path).constData()) < 0) return false;
    AVStream* stream = avformat_new_stream(out, nullptr);
    AVCodecContext* c = avcodec_alloc_context3(codec);
    bool ok = stream && c;
    if (ok) {
        c->width = w; c->height = h; c->time_base = {1, fps}; c->framerate = {fps, 1};
        c->pix_fmt = AV_PIX_FMT_YUV420P; c->gop_size = gop; c->max_b_frames = 0;
        if (QString::fromUtf8(codec->name) == "libx264") {
            av_opt_set(c->priv_data, "preset", "ultrafast", 0);
            av_opt_set(c->priv_data, "crf", "18", 0);
        } else {
            c->bit_rate = 2'000'000;
        }
        if (out->oformat->flags & AVFMT_GLOBALHEADER) c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        ok = avcodec_open2(c, codec, nullptr) >= 0 && avcodec_parameters_from_context(stream->codecpar, c) >= 0
            && avio_open(&out->pb, QFile::encodeName(path).constData(), AVIO_FLAG_WRITE) >= 0 && avformat_write_header(out, nullptr) >= 0;
    }
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    auto drain = [&] {
        while (avcodec_receive_packet(c, packet) == 0) {
            av_packet_rescale_ts(packet, c->time_base, stream->time_base);
            packet->stream_index = stream->index;
            if (av_interleaved_write_frame(out, packet) < 0) ok = false;
        }
    };
    for (int i = 0; ok && i < seconds * fps; ++i) {
        av_frame_unref(frame);
        frame->format = AV_PIX_FMT_YUV420P; frame->width = w; frame->height = h;
        ok = av_frame_get_buffer(frame, 0) >= 0;
        if (!ok) break;
        for (int y = 0; y < h; ++y) std::fill_n(frame->data[0] + qint64(y) * frame->linesize[0], w, uint8_t(levelOf(i)));
        for (int p = 1; p < 3; ++p) for (int y = 0; y < h / 2; ++y) std::fill_n(frame->data[p] + qint64(y) * frame->linesize[p], w / 2, uint8_t(128));
        frame->pts = i;
        if (i % gop == 0) { frame->pict_type = AV_PICTURE_TYPE_I; frame->flags |= AV_FRAME_FLAG_KEY; }
        ok = avcodec_send_frame(c, frame) >= 0;
        drain();
    }
    if (ok) { avcodec_send_frame(c, nullptr); drain(); ok = av_write_trailer(out) >= 0; }
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&c);
    if (out) { if (out->pb) avio_closep(&out->pb); avformat_free_context(out); }
    return ok;
}
}

class FilmstripTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    QString clip_;
    static constexpr int seconds_ = 90;
    static qint64 mid(int g) { return g * second + second / 2; }
private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        clip_ = dir_.filePath("gops.mkv");
        QVERIFY(writeGopClip(clip_, seconds_));
    }
    void tilesArriveAtTheRequestedSizeFromTheirKeyframe() {
        Filmstrip strip;
        QSignalSpy ready(&strip, &Filmstrip::tileReady);
        strip.open(clip_, seconds_ * second, {width, height});
        const QList<qint64> times{mid(5), mid(0), mid(3)};
        strip.request(times, {32, 18});
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(ready.count(), 3, 10000);
        for (const auto& args : ready) {
            const qint64 requested = args[0].toLongLong(), keyframe = args[1].toLongLong();
            const auto tile = args[2].value<QImage>();
            QVERIFY(times.contains(requested));
            QCOMPARE(keyframe, requested / second * second);
            QCOMPARE(tile.size(), QSize(32, 18));
            const int g = int(requested / second);
            QVERIFY2(std::abs(qGray(tile.pixel(16, 9)) - grayOf(levelOf(g * gop))) <= 6, qPrintable(QStringLiteral("gop %1 grey %2").arg(g).arg(qGray(tile.pixel(16, 9)))));
        }
        QCOMPARE(strip.keyframeAtOrBefore(mid(3)), 3 * second);
        QVERIFY(!strip.tile(mid(5)).isNull());
        QVERIFY(strip.tile(mid(40)).isNull());
    }
    void timesInOneGopDecodeOnce() {
        Filmstrip strip;
        QSignalSpy ready(&strip, &Filmstrip::tileReady);
        strip.open(clip_, seconds_ * second, {width, height});
        strip.request({second + 200'000, second + 800'000}, {32, 18});
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(ready.count(), 2, 10000);
        QCOMPARE(strip.stats().decoded, 1);
        // Asking again answers from the cache, queued, without another decode.
        strip.request({second + 500'000}, {32, 18});
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(ready.count(), 3, 10000);
        QCOMPARE(strip.stats().decoded, 1);
        QVERIFY(strip.stats().cached >= 1);
    }
    void aReplacingRequestDropsTheQueuedTimes() {
        Filmstrip strip;
        QSignalSpy ready(&strip, &Filmstrip::tileReady);
        strip.open(clip_, seconds_ * second, {width, height});
        QList<qint64> first;
        for (int g = 0; g < 48; ++g) first.append(mid(g));
        strip.request(first, {32, 18});
        strip.request({mid(80)}, {32, 18});  // no event loop between: the worker is still opening
        QCOMPARE(strip.stats().replaced, 1);
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(!strip.tile(mid(80)).isNull(), 10000);
        QVERIFY(strip.tile(mid(47)).isNull());
        QVERIFY(strip.stats().decoded < 48);
    }
    void cancelAndDestroyReturnPromptly() {
        QElapsedTimer timer;
        auto* strip = new Filmstrip;
        strip->open(clip_, seconds_ * second, {width, height});
        QList<qint64> times;
        for (int g = 0; g < 48; ++g) times.append(mid(g));
        strip->request(times, {32, 18});
        timer.start();
        strip->cancel();
        QVERIFY2(timer.elapsed() < 50, "cancel waited for the worker");
        strip->request(times, {64, 36});
        timer.restart();
        delete strip;
        QVERIFY2(timer.elapsed() < 1000, qPrintable(QStringLiteral("destroying took %1 ms").arg(timer.elapsed())));
        auto* skimmer = new FrameSkimmer;
        skimmer->open(clip_, {width, height});
        skimmer->request(80 * second, {}, 64);
        timer.restart();
        delete skimmer;
        QVERIFY2(timer.elapsed() < 1000, qPrintable(QStringLiteral("destroying the skimmer took %1 ms").arg(timer.elapsed())));
    }
    void aMissingClipIsReportedOnce() {
        Filmstrip strip;
        QSignalSpy failed(&strip, &Filmstrip::failed);
        strip.open(dir_.filePath("absent.mkv"), second, {width, height});
        strip.request({0, second / 2}, {32, 18});
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
        PUTGD_COMPARE_STEADY(failed.count(), 1, 100);
    }
    void theSkimmerDecodesTheExactFrameWithCoversApplied() {
        FrameSkimmer skimmer;
        QSignalSpy frames(&skimmer, &FrameSkimmer::frameReady);
        skimmer.open(clip_, {width, height});
        RecordingEdit edit;
        RecordingMask solid;
        solid.id = "m1";
        solid.kind = "solid";
        solid.rect = {0, 0, width / 2, height};
        solid.start = 0;
        solid.end = 3 * second;
        edit.masks.append(solid);
        const qint64 at = second + 500'000;  // frame 45, 15 frames past its keyframe
        skimmer.request(at, edit, 64);
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(frames.count(), 1, 10000);
        const auto args = frames.takeFirst();
        QCOMPARE(args[0].toLongLong(), at);
        QCOMPARE(args[1].toLongLong(), at);
        const auto image = args[2].value<QImage>();
        QCOMPARE(image.size(), QSize(64, 36));
        QVERIFY(qGray(image.pixel(5, 5)) <= 3);  // inside the cover
        const int expected = grayOf(levelOf(45));
        QVERIFY2(std::abs(qGray(image.pixel(60, 5)) - expected) <= 6, qPrintable(QStringLiteral("grey %1, expected %2").arg(qGray(image.pixel(60, 5))).arg(expected)));
        QVERIFY(std::abs(grayOf(levelOf(45)) - grayOf(levelOf(30))) > 12);
        // Past the cover's end the same pixel is not covered.
        skimmer.request(4 * second + 100'000, edit, 64);
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(frames.count(), 1, 10000);
        QVERIFY(qGray(frames.takeFirst()[2].value<QImage>().pixel(5, 5)) > 20);
    }
    // A2: one open skimmer answering a run of times, back and forth across
    // GOPs and within one, gives each time its own frame (timestamp and
    // picture), never the keyframe or another keyframe labelled exact.
    void everySkimAtANonKeyframeIsThatFrame() {
        FrameSkimmer skimmer;
        QSignalSpy frames(&skimmer, &FrameSkimmer::frameReady);
        skimmer.open(clip_, {width, height});
        for (const int index : {45, 47, 59, 31, 13, 76, 75, 1, 89, 44}) {
            const qint64 at = std::llround(index * 1e6 / fps);
            skimmer.request(at, {}, 64);
            PUTGD_TRY_COMPARE_WITH_TIMEOUT(frames.count(), 1, 10000);
            const auto args = frames.takeFirst();
            QCOMPARE(args[0].toLongLong(), at);
            QVERIFY2(std::llabs(args[1].toLongLong() - at) <= 1000, qPrintable(QStringLiteral("frame %1 came back at %2 us").arg(index).arg(args[1].toLongLong())));
            const int grey = qGray(args[2].value<QImage>().pixel(32, 18)), expected = grayOf(levelOf(index));
            QVERIFY2(std::abs(grey - expected) <= 3, qPrintable(QStringLiteral("frame %1: grey %2, expected %3 (its keyframe is %4)").arg(index).arg(grey).arg(expected).arg(grayOf(levelOf(index / gop * gop)))));
        }
    }
    void aCancelledSkimDropsItsAnswer() {
        FrameSkimmer skimmer;
        QSignalSpy frames(&skimmer, &FrameSkimmer::frameReady);
        skimmer.open(clip_, {width, height});
        skimmer.request(60 * second, {}, 64);
        skimmer.cancel();
        PUTGD_COMPARE_STEADY(frames.count(), 0, 400);
        skimmer.request(2 * second, {}, 64);
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(frames.count(), 1, 10000);
    }
    // W1 (memory safety): widths that are not a multiple of 16 pixels once
    // scaled, at full size and scaled down, decode into whole pictures; the
    // scaler's vector writes stay in FFmpeg's padded frame (run under ASan).
    void theSkimmerConvertsOddWidthsSafely_data() {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<int>("edge");
        QTest::newRow("638x360 full") << QSize(638, 360) << 638;
        QTest::newRow("650x182 full") << QSize(650, 182) << 650;
        QTest::newRow("650x182 to 300") << QSize(650, 182) << 300;
    }
    void theSkimmerConvertsOddWidthsSafely() {
        QFETCH(QSize, size);
        QFETCH(int, edge);
        const QString clip = dir_.filePath(QStringLiteral("odd-%1x%2.mkv").arg(size.width()).arg(size.height()));
        QVERIFY(QFile::exists(clip) || test::gopclip::write(clip, 1, size.width(), size.height()));
        FrameSkimmer skimmer;
        QSignalSpy frames(&skimmer, &FrameSkimmer::frameReady);
        skimmer.open(clip, size);
        skimmer.request(second / 2, {}, edge);
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(frames.count(), 1, 10000);
        const auto image = frames.takeFirst()[2].value<QImage>();
        QCOMPARE(std::max(image.width(), image.height()), edge);
        const int expected = grayOf(levelOf(15));
        for (const QPoint p : {QPoint(0, 0), QPoint(image.width() - 1, image.height() - 1)})
            QVERIFY2(std::abs(qGray(image.pixel(p)) - expected) <= 6, qPrintable(QStringLiteral("grey %1 at (%2,%3), expected %4").arg(qGray(image.pixel(p))).arg(p.x()).arg(p.y()).arg(expected)));
    }
    // W2 (privacy): a blur too small to show many preview pixels is still
    // previewed as a blur, as the export renders it, never as a black box.
    void aSmallBlurIsPreviewedAsABlur() {
        QImage preview(64, 36, QImage::Format_RGB32);
        for (int x = 0; x < 64; ++x)
            for (int y = 0; y < 36; ++y) preview.setPixel(x, y, (x % 2) ? qRgb(200, 200, 200) : qRgb(100, 100, 100));
        RecordingMask blur;
        blur.kind = "blur";
        blur.strength = 12;
        blur.rect = {200, 200, 60, 60};  // 3×3 preview pixels of a 1280×720 canvas
        paintCoverPreview(preview, blur, {1280, 720});
        const int grey = qGray(preview.pixel(11, 11));
        QVERIFY2(grey > 120 && grey < 180, qPrintable(QString::number(grey)));  // averaged, not black, not untouched
    }
    // #2501: hardware (Auto) and software decode produce identical frame times,
    // keyframe times, cover results and picture content across seeks and playback.
    void hardwareAndSoftwareGiveIdenticalFramesAndTimes() {
        const QSize hd(320, 180);
        const QString hdClip = dir_.filePath("parity-320x180.mkv");
        QVERIFY(writeH264GopClip(hdClip, 4, hd.width(), hd.height()) || test::gopclip::write(hdClip, 4, hd.width(), hd.height()));

        // Filmstrip parity.
        Filmstrip autoStrip, swStrip;
        swStrip.setDecodeHooksForTest({HwDecodeMode::SoftwareOnly, 0});
        QSignalSpy autoTiles(&autoStrip, &Filmstrip::tileReady), swTiles(&swStrip, &Filmstrip::tileReady);
        autoStrip.open(hdClip, 4 * second, hd);
        swStrip.open(hdClip, 4 * second, hd);
        const QList<qint64> tileTimes{mid(0), mid(3), mid(1), mid(2)};
        autoStrip.request(tileTimes, {64, 36});
        swStrip.request(tileTimes, {64, 36});
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(autoTiles.count(), 4, 10000);
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(swTiles.count(), 4, 10000);
        QVERIFY(!autoStrip.decoder().isEmpty());
        QVERIFY2(swStrip.decoder().endsWith(QLatin1String("/software")), qPrintable(swStrip.decoder()));
        for (int i = 0; i < 4; ++i) {
            QCOMPARE(autoTiles[i][0].toLongLong(), swTiles[i][0].toLongLong());
            QCOMPARE(autoTiles[i][1].toLongLong(), swTiles[i][1].toLongLong());
            const auto a = autoTiles[i][2].value<QImage>(), b = swTiles[i][2].value<QImage>();
            QCOMPARE(a.size(), b.size());
            QVERIFY2(std::abs(qGray(a.pixel(32, 18)) - qGray(b.pixel(32, 18))) <= 4,
                     qPrintable(QStringLiteral("tile %1: auto=%2 sw=%3").arg(i).arg(qGray(a.pixel(32, 18))).arg(qGray(b.pixel(32, 18)))));
        }

        // FrameSkimmer parity across forward, backward and mid-GOP seeks with a cover.
        RecordingEdit edit;
        RecordingMask solid;
        solid.id = "m1";
        solid.kind = "solid";
        solid.rect = {0, 0, hd.width() / 2, hd.height()};
        solid.start = second;
        solid.end = 3 * second;
        edit.masks.append(solid);

        FrameSkimmer autoSkim, swSkim;
        swSkim.setDecodeHooksForTest({HwDecodeMode::SoftwareOnly, 0});
        QSignalSpy autoFrames(&autoSkim, &FrameSkimmer::frameReady), swFrames(&swSkim, &FrameSkimmer::frameReady);
        autoSkim.open(hdClip, hd);
        swSkim.open(hdClip, hd);
        for (const int index : {0, 1, 13, 30, 31, 45, 47, 59, 44, 75, 76, 89, 119}) {
            const qint64 at = std::llround(index * 1e6 / fps);
            autoSkim.request(at, edit, 160);
            swSkim.request(at, edit, 160);
            PUTGD_TRY_COMPARE_WITH_TIMEOUT(autoFrames.count(), 1, 10000);
            PUTGD_TRY_COMPARE_WITH_TIMEOUT(swFrames.count(), 1, 10000);
            const auto a = autoFrames.takeFirst(), b = swFrames.takeFirst();
            QCOMPARE(a[0].toLongLong(), b[0].toLongLong());
            QCOMPARE(a[1].toLongLong(), b[1].toLongLong());
            const auto imgA = a[2].value<QImage>(), imgB = b[2].value<QImage>();
            QCOMPARE(imgA.size(), imgB.size());
            QVERIFY2(std::abs(qGray(imgA.pixel(20, 45)) - qGray(imgB.pixel(20, 45))) <= 4,
                     qPrintable(QStringLiteral("frame %1 covered pixel: auto=%2 sw=%3").arg(index).arg(qGray(imgA.pixel(20, 45))).arg(qGray(imgB.pixel(20, 45)))));
            QVERIFY2(std::abs(qGray(imgA.pixel(140, 45)) - qGray(imgB.pixel(140, 45))) <= 4,
                     qPrintable(QStringLiteral("frame %1 open pixel: auto=%2 sw=%3").arg(index).arg(qGray(imgA.pixel(140, 45))).arg(qGray(imgB.pixel(140, 45)))));
        }
        QVERIFY(!autoSkim.decoder().isEmpty());
        QVERIFY2(swSkim.decoder().endsWith(QLatin1String("/software")), qPrintable(swSkim.decoder()));

        // FrameSequence parity across sequential playback and a seek across a cut.
        FrameSequence autoSeq, swSeq;
        swSeq.setDecodeHooksForTest({HwDecodeMode::SoftwareOnly, 0});
        QVERIFY(!autoSeq.open(hdClip, second + 200'000));
        QVERIFY(!swSeq.open(hdClip, second + 200'000));
        for (int i = 0; i < 10; ++i) {
            QImage imgA, imgB;
            qint64 usA = -1, usB = -1;
            Error errA, errB;
            QVERIFY2(autoSeq.next(edit, 160, hd, imgA, usA, &errA), qPrintable(errA.message));
            QVERIFY2(swSeq.next(edit, 160, hd, imgB, usB, &errB), qPrintable(errB.message));
            QCOMPARE(usA, usB);
            QCOMPARE(imgA.size(), imgB.size());
            QVERIFY(std::abs(qGray(imgA.pixel(140, 45)) - qGray(imgB.pixel(140, 45))) <= 4);
        }
        QVERIFY(!autoSeq.seek(hdClip, 3 * second + 100'000));
        QVERIFY(!swSeq.seek(hdClip, 3 * second + 100'000));
        for (int i = 0; i < 5; ++i) {
            QImage imgA, imgB;
            qint64 usA = -1, usB = -1;
            QVERIFY(autoSeq.next(edit, 160, hd, imgA, usA));
            QVERIFY(swSeq.next(edit, 160, hd, imgB, usB));
            QCOMPARE(usA, usB);
            QVERIFY(std::abs(qGray(imgA.pixel(140, 45)) - qGray(imgB.pixel(140, 45))) <= 4);
        }
        QVERIFY(!autoSeq.decoder().isEmpty());
        QVERIFY2(swSeq.decoder().endsWith(QLatin1String("/software")), qPrintable(swSeq.decoder()));
    }
    // #2501: when no usable hardware driver is available, Auto opens software
    // silently and decodes exact frames.
    void fallsBackSilentlyWhenHardwareUnavailable() {
        const bool hadVa = qEnvironmentVariableIsSet("LIBVA_DRIVER_NAME");
        const QByteArray oldVa = qgetenv("LIBVA_DRIVER_NAME");
        qputenv("LIBVA_DRIVER_NAME", "none");
        auto restore = qScopeGuard([&] {
            if (hadVa) qputenv("LIBVA_DRIVER_NAME", oldVa);
            else qunsetenv("LIBVA_DRIVER_NAME");
        });
        {
            FrameSkimmer skimmer;
            QSignalSpy frames(&skimmer, &FrameSkimmer::frameReady);
            QSignalSpy failed(&skimmer, &FrameSkimmer::failed);
            skimmer.open(clip_, {width, height});
            const qint64 at = std::llround(45 * 1e6 / fps);
            skimmer.request(at, {}, 64);
            PUTGD_TRY_COMPARE_WITH_TIMEOUT(frames.count(), 1, 10000);
            QCOMPARE(failed.count(), 0);
            QVERIFY2(skimmer.decoder().endsWith(QLatin1String("/software")) || skimmer.decoder().endsWith(QLatin1String("/cuda")),
                     qPrintable(skimmer.decoder()));
            const auto args = frames.takeFirst();
            QCOMPARE(args[0].toLongLong(), at);
            QVERIFY(std::llabs(args[1].toLongLong() - at) <= 1000);
            QVERIFY(std::abs(qGray(args[2].value<QImage>().pixel(32, 18)) - grayOf(levelOf(45))) <= 4);
        }
    }
    // #2501: a mid-stream hardware failure in Filmstrip, FrameSkimmer (mid-GOP
    // forward decode) or FrameSequence falls back to software without losing
    // the frame or the seek position.
    void midStreamHardwareFailureFallsBackWithoutLosingFrame() {
        const QSize hd(320, 180);
        const QString hdClip = dir_.filePath("fallback-320x180.mkv");
        const bool h264 = writeH264GopClip(hdClip, 4, hd.width(), hd.height());
        QVERIFY(h264 || test::gopclip::write(hdClip, 4, hd.width(), hd.height()));

        // Reference software results.
        auto softwareFrame = [&](int index, qint64& outUs, int& outGrey) {
            FrameSkimmer sw;
            sw.setDecodeHooksForTest({HwDecodeMode::SoftwareOnly, 0});
            QSignalSpy ready(&sw, &FrameSkimmer::frameReady);
            sw.open(hdClip, hd);
            const qint64 at = std::llround(index * 1e6 / fps);
            sw.request(at, {}, 160);
            PUTGD_TRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
            const auto args = ready.takeFirst();
            outUs = args[1].toLongLong();
            outGrey = qGray(args[2].value<QImage>().pixel(80, 45));
        };

        auto runFallbackChecks = [&](HwDecodeMode mode) {
            qint64 ref40Us = 0, ref45Us = 0, ref15Us = 0;
            int ref40G = 0, ref45G = 0, ref15G = 0;
            softwareFrame(40, ref40Us, ref40G);
            softwareFrame(45, ref45Us, ref45G);
            softwareFrame(15, ref15Us, ref15G);

            // 1. FrameSkimmer: frame 40 succeeds on hardware, frame 45 (same GOP,
            // forward decode) fails on hardware and must fall back cleanly without
            // losing frame 45, then frame 15 stays on software.
            {
                FrameSkimmer skimmer;
                skimmer.setDecodeHooksForTest({mode, 2});
                QSignalSpy ready(&skimmer, &FrameSkimmer::frameReady);
                QSignalSpy failed(&skimmer, &FrameSkimmer::frameFailed);
                skimmer.open(hdClip, hd);

                skimmer.request(std::llround(40 * 1e6 / fps), {}, 160);
                PUTGD_TRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
                const auto f40 = ready.takeFirst();
                QCOMPARE(f40[1].toLongLong(), ref40Us);
                QVERIFY(std::abs(qGray(f40[2].value<QImage>().pixel(80, 45)) - ref40G) <= 4);
                QVERIFY2(!skimmer.decoder().endsWith(QLatin1String("/software")), qPrintable(skimmer.decoder()));

                // Same GOP forward decode triggers hardware failure #2 and falls back.
                skimmer.request(std::llround(45 * 1e6 / fps), {}, 160);
                PUTGD_TRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
                const auto f45 = ready.takeFirst();
                QCOMPARE(f45[1].toLongLong(), ref45Us);
                QVERIFY(std::abs(qGray(f45[2].value<QImage>().pixel(80, 45)) - ref45G) <= 4);
                QVERIFY2(skimmer.decoder().endsWith(QLatin1String("/software")), qPrintable(skimmer.decoder()));

                // Subsequent seek stays on software.
                skimmer.request(std::llround(15 * 1e6 / fps), {}, 160);
                PUTGD_TRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
                const auto f15 = ready.takeFirst();
                QCOMPARE(f15[1].toLongLong(), ref15Us);
                QVERIFY(std::abs(qGray(f15[2].value<QImage>().pixel(80, 45)) - ref15G) <= 4);
                QVERIFY2(skimmer.decoder().endsWith(QLatin1String("/software")), qPrintable(skimmer.decoder()));
                QCOMPARE(failed.count(), 0);
            }

            // 2. Filmstrip: tile 1 succeeds on hardware, tile 2 fails on hardware
            // and falls back without losing tile 2.
            {
                Filmstrip strip;
                strip.setDecodeHooksForTest({mode, 2});
                QSignalSpy ready(&strip, &Filmstrip::tileReady);
                QSignalSpy failed(&strip, &Filmstrip::failed);
                strip.open(hdClip, 4 * second, hd);
                strip.request({mid(0), mid(2), mid(3)}, {64, 36});
                PUTGD_TRY_COMPARE_WITH_TIMEOUT(ready.count(), 3, 10000);
                QCOMPARE(failed.count(), 0);
                QVERIFY2(strip.decoder().endsWith(QLatin1String("/software")), qPrintable(strip.decoder()));
                for (const int g : {0, 2, 3}) {
                    const QImage tile = strip.tile(mid(g));
                    QVERIFY(!tile.isNull());
                    QVERIFY(std::abs(qGray(tile.pixel(32, 18)) - grayOf(levelOf(g * gop))) <= 6);
                }
            }

            // 3. FrameSequence: playback frame 1 succeeds on hardware, frame 2
            // fails mid-stream and falls back without dropping or repeating a frame.
            {
                const qint64 startUs = std::llround(40 * 1e6 / fps);
                FrameSequence swSeq, hwSeq;
                swSeq.setDecodeHooksForTest({HwDecodeMode::SoftwareOnly, 0});
                hwSeq.setDecodeHooksForTest({mode, 2});
                QVERIFY(!swSeq.open(hdClip, startUs));
                QVERIFY(!hwSeq.open(hdClip, startUs));
                for (int i = 0; i < 5; ++i) {
                    QImage imgSw, imgHw;
                    qint64 usSw = -1, usHw = -1;
                    Error err;
                    QVERIFY(swSeq.next({}, 160, hd, imgSw, usSw));
                    QVERIFY2(hwSeq.next({}, 160, hd, imgHw, usHw, &err), qPrintable(err.message));
                    QCOMPARE(usHw, usSw);
                    QVERIFY(std::abs(qGray(imgHw.pixel(80, 45)) - qGray(imgSw.pixel(80, 45))) <= 4);
                    if (i == 0) QVERIFY2(!hwSeq.decoder().endsWith(QLatin1String("/software")), qPrintable(hwSeq.decoder()));
                    else QVERIFY2(hwSeq.decoder().endsWith(QLatin1String("/software")), qPrintable(hwSeq.decoder()));
                }
            }
        };

        // Always exercise the complete mid-stream fallback state machine (works on headless CI too).
        runFallbackChecks(HwDecodeMode::SimulatedHardware);

        // On hosts with a real GPU H.264 decoder, also prove real hardware mid-stream fallback.
        if (h264) {
            FrameSequence probe;
            QVERIFY(!probe.open(hdClip, 0));
            QImage probeImg;
            qint64 probeUs = 0;
            QVERIFY(probe.next({}, 160, hd, probeImg, probeUs));
            if (!probe.decoder().endsWith(QLatin1String("/software"))) {
                runFallbackChecks(HwDecodeMode::Auto);
            }
        }
    }

    // When hardware readback exceeds the 60 Hz frame budget over the first
    // three transfers, FrameSkimmer and FrameSequence automatically switch to
    // software without losing a frame or shifting timestamps.
    void slowHardwareTransferFallsBackToSoftware() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QSize hd(320, 180);
        const QString hdClip = dir.filePath("slow-hw.mkv");
        if (!writeH264GopClip(hdClip, 4, hd.width(), hd.height())) {
            QVERIFY(test::gopclip::write(hdClip, 4, hd.width(), hd.height()));
        }

        // 1. FrameSkimmer: first 2 transfers stay hardware, 3rd triggers switch
        // to software without dropping or shifting frame 3 or subsequent frames.
        {
            FrameSkimmer swSkim, hwSkim;
            swSkim.setDecodeHooksForTest({HwDecodeMode::SoftwareOnly, 0, 0});
            hwSkim.setDecodeHooksForTest({HwDecodeMode::SimulatedHardware, 0, 25});
            swSkim.open(hdClip, hd);
            hwSkim.open(hdClip, hd);
            const QList<qint64> times{100000, 166667, 233333, 300000, 1500000};
            for (int i = 0; i < times.size(); ++i) {
                QSignalSpy swSpy(&swSkim, &FrameSkimmer::frameReady);
                QSignalSpy hwSpy(&hwSkim, &FrameSkimmer::frameReady);
                swSkim.request(times[i], {}, 160);
                hwSkim.request(times[i], {}, 160);
                PUTGD_TRY_COMPARE_WITH_TIMEOUT(swSpy.count(), 1, 10000);
                PUTGD_TRY_COMPARE_WITH_TIMEOUT(hwSpy.count(), 1, 10000);
                QCOMPARE(hwSpy.first()[1].toLongLong(), swSpy.first()[1].toLongLong());
                const QImage imgSw = swSpy.first()[2].value<QImage>();
                const QImage imgHw = hwSpy.first()[2].value<QImage>();
                QCOMPARE(imgHw.size(), imgSw.size());
                QVERIFY(std::abs(qGray(imgHw.pixel(80, 45)) - qGray(imgSw.pixel(80, 45))) <= 4);
                if (i < 2) QVERIFY2(!hwSkim.decoder().endsWith(QLatin1String("/software")), qPrintable(hwSkim.decoder()));
                else QVERIFY2(hwSkim.decoder().endsWith(QLatin1String("/software")), qPrintable(hwSkim.decoder()));
            }
        }

        // 2. FrameSequence: playback delivers all 5 frames seamlessly across the
        // slow-transfer switch on frame 3.
        {
            FrameSequence swSeq, hwSeq;
            swSeq.setDecodeHooksForTest({HwDecodeMode::SoftwareOnly, 0, 0});
            hwSeq.setDecodeHooksForTest({HwDecodeMode::SimulatedHardware, 0, 25});
            QVERIFY(!swSeq.open(hdClip, 200000));
            QVERIFY(!hwSeq.open(hdClip, 200000));
            for (int i = 0; i < 5; ++i) {
                QImage imgSw, imgHw;
                qint64 usSw = -1, usHw = -1;
                Error err;
                QVERIFY(swSeq.next({}, 160, hd, imgSw, usSw));
                QVERIFY2(hwSeq.next({}, 160, hd, imgHw, usHw, &err), qPrintable(err.message));
                QCOMPARE(usHw, usSw);
                QCOMPARE(imgHw.size(), imgSw.size());
                QVERIFY(std::abs(qGray(imgHw.pixel(80, 45)) - qGray(imgSw.pixel(80, 45))) <= 4);
                if (i < 2) QVERIFY2(!hwSeq.decoder().endsWith(QLatin1String("/software")), qPrintable(hwSeq.decoder()));
                else QVERIFY2(hwSeq.decoder().endsWith(QLatin1String("/software")), qPrintable(hwSeq.decoder()));
            }
        }
    }

    // #2520: VA-API enumeration skips NVIDIA DRM render nodes (vendor 0x10de or
    // DRIVER=nvidia in sysfs) while keeping Intel (0x8086), AMD (0x1002), and
    // nodes without sysfs metadata, and skips all VA-API nodes when
    // LIBVA_DRIVER_NAME=nvidia.
    void vaapiRenderNodesFiltersNvidiaAndRespectsEnv() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString devDri = root.filePath(QStringLiteral("dev/dri"));
        const QString sysDrm = root.filePath(QStringLiteral("sys/class/drm"));
        QVERIFY(QDir().mkpath(devDri));
        QVERIFY(QDir().mkpath(sysDrm));

        auto touchFile = [](const QString& path, const QByteArray& content) {
            QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            if (!content.isEmpty()) QCOMPARE(f.write(content), content.size());
        };
        auto addNode = [&](int minor, const QByteArray& vendor, const QByteArray& uevent) {
            const QString name = QStringLiteral("renderD%1").arg(minor);
            touchFile(QStringLiteral("%1/%2").arg(devDri, name), {});
            if (!vendor.isEmpty())
                touchFile(QStringLiteral("%1/%2/device/vendor").arg(sysDrm, name), vendor);
            if (!uevent.isEmpty())
                touchFile(QStringLiteral("%1/%2/device/uevent").arg(sysDrm, name), uevent);
        };

        // Hybrid layout: Intel (128), NVIDIA vendor+driver (129), AMD (130),
        // NVIDIA uppercase vendor only (131), NVIDIA uevent only (132),
        // missing sysfs metadata (133).
        addNode(128, "0x8086\n", "DRIVER=i915\nPCI_ID=8086:3E9B\n");
        addNode(129, "0x10de\n", "DRIVER=nvidia\nPCI_ID=10DE:1FB8\n");
        addNode(130, "0x1002\n", "DRIVER=amdgpu\nPCI_ID=1002:15BF\n");
        addNode(131, "0x10DE\n", {});
        addNode(132, {}, "PCI_CLASS=30200\nDRIVER=NVIDIA\n");
        addNode(133, {}, {});

        const QStringList expected{
            devDri + QStringLiteral("/renderD128"),
            devDri + QStringLiteral("/renderD130"),
            devDri + QStringLiteral("/renderD133"),
        };
        QCOMPARE(vaapiRenderNodes(devDri, sysDrm, {}), expected);
        QCOMPARE(vaapiRenderNodes(devDri, sysDrm, QStringLiteral("iHD")), expected);
        QVERIFY(!isNvidiaDrmNode(QString(), sysDrm));
        QVERIFY(isNvidiaDrmNode(devDri + QStringLiteral("/renderD129"), sysDrm));
        QVERIFY(isNvidiaDrmNode(devDri + QStringLiteral("/renderD131"), sysDrm));
        QVERIFY(isNvidiaDrmNode(devDri + QStringLiteral("/renderD132"), sysDrm));
        QVERIFY(!isNvidiaDrmNode(devDri + QStringLiteral("/renderD128"), sysDrm));
        QVERIFY(!isNvidiaDrmNode(devDri + QStringLiteral("/renderD130"), sysDrm));
        QVERIFY(!isNvidiaDrmNode(devDri + QStringLiteral("/renderD133"), sysDrm));

        // LIBVA_DRIVER_NAME=nvidia (case-insensitive, trimmed) skips all VA-API nodes.
        QVERIFY(vaapiRenderNodes(devDri, sysDrm, QStringLiteral("nvidia")).isEmpty());
        QVERIFY(vaapiRenderNodes(devDri, sysDrm, QStringLiteral("  NVIDIA \n")).isEmpty());

        // openVaapiFramesFromNodes tries only filtered non-NVIDIA nodes (never nullptr/empty).
        QStringList attempted;
        AVBufferRef* dev = nullptr;
        AVBufferRef* frames = nullptr;
        const bool opened = openVaapiFramesFromNodes(
            vaapiRenderNodes(devDri, sysDrm, {}), QSize(320, 240), 4, dev, frames,
            [&](AVBufferRef**, const QString& node) {
                attempted.append(node);
                return AVERROR(ENODEV);
            });
        QVERIFY(!opened);
        QCOMPARE(dev, nullptr);
        QCOMPARE(frames, nullptr);
        QCOMPARE(attempted, expected);

        // Single-GPU NVIDIA layout: vaapiRenderNodes() is empty and openVaapiFramesFromNodes
        // never attempts any device (no default nullptr fallback).
        QTemporaryDir nvidiaOnly;
        QVERIFY(nvidiaOnly.isValid());
        const QString nvDev = nvidiaOnly.filePath(QStringLiteral("dev/dri"));
        const QString nvSys = nvidiaOnly.filePath(QStringLiteral("sys/class/drm"));
        touchFile(nvDev + QStringLiteral("/renderD128"), {});
        touchFile(nvSys + QStringLiteral("/renderD128/device/vendor"), "0x10de\n");
        touchFile(nvSys + QStringLiteral("/renderD128/device/uevent"), "DRIVER=nvidia\n");
        QVERIFY(vaapiRenderNodes(nvDev, nvSys, {}).isEmpty());
        QStringList nvAttempted;
        QVERIFY(!openVaapiFramesFromNodes(
            vaapiRenderNodes(nvDev, nvSys, {}), QSize(320, 240), 4, dev, frames,
            [&](AVBufferRef**, const QString& node) {
                nvAttempted.append(node);
                return AVERROR(ENODEV);
            }));
        QVERIFY(nvAttempted.isEmpty());

        // Real env path: LIBVA_DRIVER_NAME=nvidia makes vaapiRenderNodes() empty,
        // openVaapiFrames() fail immediately without touching libva, and FrameSkimmer
        // decode cleanly without using VA-API.
        const bool hadVa = qEnvironmentVariableIsSet("LIBVA_DRIVER_NAME");
        const QByteArray oldVa = qgetenv("LIBVA_DRIVER_NAME");
        qputenv("LIBVA_DRIVER_NAME", "nvidia");
        auto restore = qScopeGuard([&] {
            if (hadVa) qputenv("LIBVA_DRIVER_NAME", oldVa);
            else qunsetenv("LIBVA_DRIVER_NAME");
        });
        QVERIFY(vaapiRenderNodes().isEmpty());
        QVERIFY(!openVaapiFrames(QSize(320, 240), 4, dev, frames));
        QCOMPARE(dev, nullptr);
        QCOMPARE(frames, nullptr);
        {
            FrameSkimmer skimmer;
            QSignalSpy ready(&skimmer, &FrameSkimmer::frameReady);
            QSignalSpy failed(&skimmer, &FrameSkimmer::failed);
            skimmer.open(clip_, {width, height});
            const qint64 at = std::llround(45 * 1e6 / fps);
            skimmer.request(at, {}, 64);
            PUTGD_TRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
            QCOMPARE(failed.count(), 0);
            QVERIFY2(!skimmer.decoder().endsWith(QLatin1String("/vaapi")), qPrintable(skimmer.decoder()));
        }
    }
};

QTEST_MAIN(FilmstripTest)
#include "test_filmstrip.moc"
