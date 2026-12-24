#include "record/ImageCopySource.h"
#include "record/RecordingPipeline.h"
#include "fixtures/Waits.h"
#include <QFileInfo>
#include <QImage>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <array>
#include <cmath>
#include <cstring>
#include <gst/app/gstappsrc.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

// #3100: the start of a recording whose frames the recorder fetches itself (Hyprland, Budgie). The
// pipeline is the real one; this ImageCopySource stands in for the compositor's and pushes a new
// picture every 20 ms from its own thread, as the real one does.
namespace putgd::record {
struct ImageCopySource::Impl {
    GstElement* appsrc = nullptr;
    std::thread thread;
    std::atomic_bool stopping{false};
    std::atomic_int pushed{0};
    int attached = 0;
    std::atomic_bool gateOpen{true};
    bool colorChart = false;
    qint64 clipTimeAtAttach = -1;  // how long the clip had been running when the pictures started
    void run() {
        while (!gateOpen && !stopping) g_usleep(5000);
        for (guint8 shade = 0; !stopping; shade += 7) {
            GstBuffer* buffer = gst_buffer_new_allocate(nullptr, 320 * 240 * 4, nullptr);
            if (colorChart) {
                GstMapInfo map{};
                if (gst_buffer_map(buffer, &map, GST_MAP_WRITE)) {
                    // 4 vertical BGRx patches (black, gray, red, green) + 1 moving top strip so frames stay distinct.
                    static constexpr std::array<std::array<guint8, 4>, 4> patches{{
                        {0, 0, 0, 255}, {128, 128, 128, 255}, {0, 0, 255, 255}, {0, 255, 0, 255},
                    }};
                    for (int y = 0; y < 240; ++y) {
                        auto* row = map.data + y * 320 * 4;
                        for (int x = 0; x < 320; ++x) {
                            const auto& c = patches[x / 80];
                            row[x * 4 + 0] = (y < 8) ? shade : c[0];
                            row[x * 4 + 1] = (y < 8) ? shade : c[1];
                            row[x * 4 + 2] = (y < 8) ? shade : c[2];
                            row[x * 4 + 3] = 255;
                        }
                    }
                    gst_buffer_unmap(buffer, &map);
                }
            } else {
                gst_buffer_memset(buffer, 0, shade, 320 * 240 * 4);
            }
            GST_BUFFER_PTS(buffer) = GstClockTime(g_get_monotonic_time()) * 1000;
            if (gst_app_src_push_buffer(GST_APP_SRC(appsrc), buffer) != GST_FLOW_OK) return;
            ++pushed;
            g_usleep(20000);
        }
    }
};
ImageCopySource::ImageCopySource() : d_(std::make_unique<Impl>()) {}
ImageCopySource::~ImageCopySource() { stop(); if (d_->appsrc) gst_object_unref(d_->appsrc); }
QString ImageCopySource::caps() const { return QStringLiteral("video/x-raw,format=BGRx,width=320,height=240,framerate=0/1"); }
void ImageCopySource::attach(GstElement* appsrc, std::function<void(Error)>) {
    if (d_->thread.joinable()) return;
    if (d_->appsrc) gst_object_unref(d_->appsrc);
    d_->appsrc = GST_ELEMENT(gst_object_ref(appsrc));
    d_->stopping = false;
    d_->pushed = 0;
    ++d_->attached;
    d_->clipTimeAtAttach = qint64(g_get_monotonic_time()) * 1000 - qint64(gst_element_get_base_time(appsrc));
    d_->thread = std::thread([d = d_.get()] { d->run(); });
}
void ImageCopySource::stop() { d_->stopping = true; if (d_->thread.joinable()) d_->thread.join(); }

class RecordingImageCopyStart : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    QString encoder_, failing_;
    QString clip() const { return dir_.filePath(QString::fromLatin1(QTest::currentTestFunction()) + ".mkv"); }
    RecordingPipeline::Options options(ImageCopySource& source, const QStringList& encoders) {
        RecordingPipeline::Options options;
        options.imageCopy = &source;
        options.rect = QRect(0, 0, 320, 240);
        options.output = clip();
        options.encoders = encoders;
        return options;
    }
    static qint64 framesIn(const QString& path) {
        GstElement* reader = gst_parse_launch(("filesrc location=\"" + path + "\" ! matroskademux ! fakesink name=sink sync=false").toUtf8().constData(), nullptr);
        GstElement* sink = gst_bin_get_by_name(GST_BIN(reader), "sink");
        std::atomic<qint64> frames{0};
        GstPad* pad = gst_element_get_static_pad(sink, "sink");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, [](GstPad*, GstPadProbeInfo*, gpointer count) { ++*static_cast<std::atomic<qint64>*>(count); return GST_PAD_PROBE_OK; }, &frames, nullptr);
        gst_element_set_state(reader, GST_STATE_PLAYING);
        GstBus* bus = gst_element_get_bus(reader);
        GstMessage* end = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        const bool whole = end && GST_MESSAGE_TYPE(end) == GST_MESSAGE_EOS;
        if (end) gst_message_unref(end);
        gst_element_set_state(reader, GST_STATE_NULL);
        for (gpointer object : {gpointer(bus), gpointer(pad), gpointer(sink), gpointer(reader)}) gst_object_unref(object);
        return whole ? frames.load() : -1;
    }
    // Decode one frame honoring its declared H.264 VUI colorspace and range
    // (previewFrame currently uses libswscale's default BT.601 matrix).
    static bool decodeFrameRespectingColorimetry(const QString& path, QImage& out, AVColorSpace& colorspace, AVColorRange& range) {
        AVFormatContext* format = nullptr;
        if (avformat_open_input(&format, path.toUtf8().constData(), nullptr, nullptr) < 0) return false;
        const auto closeFmt = qScopeGuard([&] { avformat_close_input(&format); });
        if (avformat_find_stream_info(format, nullptr) < 0) return false;
        int streamIndex = -1;
        for (unsigned i = 0; i < format->nb_streams; ++i)
            if (format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { streamIndex = int(i); break; }
        if (streamIndex < 0) return false;
        const AVCodecParameters* par = format->streams[streamIndex]->codecpar;
        const AVCodec* codec = avcodec_find_decoder(par->codec_id);
        if (!codec) return false;
        AVCodecContext* dec = avcodec_alloc_context3(codec);
        if (!dec) return false;
        const auto closeDec = qScopeGuard([&] { avcodec_free_context(&dec); });
        if (avcodec_parameters_to_context(dec, par) < 0 || avcodec_open2(dec, codec, nullptr) < 0) return false;
        AVPacket* pkt = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        const auto freeMedia = qScopeGuard([&] { av_packet_free(&pkt); av_frame_free(&frame); });
        bool got = false;
        while (!got && av_read_frame(format, pkt) >= 0) {
            if (pkt->stream_index == streamIndex && avcodec_send_packet(dec, pkt) >= 0)
                got = avcodec_receive_frame(dec, frame) == 0;
            av_packet_unref(pkt);
        }
        if (!got) {
            avcodec_send_packet(dec, nullptr);
            got = avcodec_receive_frame(dec, frame) == 0;
        }
        if (!got) return false;
        colorspace = frame->colorspace;
        range = frame->color_range;
        int swsCs = SWS_CS_DEFAULT;
        if (colorspace == AVCOL_SPC_BT709) swsCs = SWS_CS_ITU709;
        else if (colorspace == AVCOL_SPC_SMPTE170M || colorspace == AVCOL_SPC_BT470BG) swsCs = SWS_CS_ITU601;
        const int srcRange = (range == AVCOL_RANGE_JPEG) ? 1 : 0;
        SwsContext* sws = sws_getContext(frame->width, frame->height, AVPixelFormat(frame->format),
                                         frame->width, frame->height, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws) return false;
        const auto freeSws = qScopeGuard([&] { sws_freeContext(sws); });
        const int* table = sws_getCoefficients(swsCs);
        sws_setColorspaceDetails(sws, table, srcRange, table, 1, 0, 1 << 16, 1 << 16);
        AVFrame* rgb = av_frame_alloc();
        const auto freeRgb = qScopeGuard([&] { av_frame_free(&rgb); });
        rgb->format = AV_PIX_FMT_BGRA;
        rgb->width = frame->width;
        rgb->height = frame->height;
        if (av_frame_get_buffer(rgb, 64) < 0) return false;
        sws_scale(sws, frame->data, frame->linesize, 0, frame->height, rgb->data, rgb->linesize);
        out = QImage(frame->width, frame->height, QImage::Format_RGB32);
        for (int y = 0; y < frame->height; ++y)
            std::memcpy(out.scanLine(y), rgb->data[0] + qint64(y) * rgb->linesize[0], size_t(frame->width) * 4);
        return true;
    }
private slots:
    void initTestCase() {
        gst_init(nullptr, nullptr);
        for (const char* name : {"x264enc", "openh264enc"}) if (GstElementFactory* factory = encoder_.isEmpty() ? gst_element_factory_find(name) : nullptr) { encoder_ = name; gst_object_unref(factory); }
        if (encoder_.isEmpty()) {
            for (const char* name : {"vah264lpenc", "vah264enc"}) if (GstElementFactory* factory = encoder_.isEmpty() ? gst_element_factory_find(name) : nullptr) { encoder_ = name; gst_object_unref(factory); }
        }
        QVERIFY2(!encoder_.isEmpty(), "no H.264 encoder");
        // Starts like any other, then fails on its first picture.
        failing_ = encoder_.startsWith("va") ? QString() : ("identity error-after=1 ! " + encoder_);
    }
    // The first picture was fetched only after the start's wait of 1.5 s, which nothing but a picture
    // can end sooner: every clip began with a still picture of that length.
    void thePicturesStartWithTheClip() {
        ImageCopySource source;
        RecordingPipeline pipeline;
        const auto error = pipeline.start(options(source, {encoder_}));
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY2(source.d_->clipTimeAtAttach < 1'000'000'000, qPrintable(QStringLiteral("the pictures started %1 ms into the clip").arg(source.d_->clipTimeAtAttach / 1000000)));
        QVERIFY(source.d_->pushed > 0);
        // A slow machine's encoder may give its first picture only after the start's own wait.
        PUTGD_TRY_VERIFY(gst_element_get_state(pipeline.pipeline_, nullptr, nullptr, 0) != GST_STATE_CHANGE_ASYNC);
        pipeline.cancel();
        QVERIFY(!source.d_->thread.joinable());
    }
    void theNextEncoderStartsWithItsOwnPictures() {
        if (failing_.isEmpty()) QSKIP("software encoder required for synthetic failing encoder chain");
        ImageCopySource source;
        RecordingPipeline pipeline;
        const auto error = pipeline.start(options(source, {failing_, encoder_}));
        QVERIFY2(!error, qPrintable(error.message));
        QCOMPARE(pipeline.encoder_, encoder_); QCOMPARE(source.d_->attached, 2);
        // The clip's time is the second attempt's own, from its first picture.
        QVERIFY(source.d_->clipTimeAtAttach < 1'000'000'000);
        const int before = source.d_->pushed;
        PUTGD_TRY_VERIFY(source.d_->pushed > before + 10);
        qint64 durationUs = 0; bool stopped = false;
        pipeline.stop([&](Error e, qint64 us) { stopped = !e; durationUs = us; });
        PUTGD_TRY_VERIFY(stopped);
        QVERIFY(durationUs > 0); QVERIFY(QFileInfo(clip()).size() > 0);
        QVERIFY(!source.d_->thread.joinable());
    }
    void nothingFetchesOnAfterEveryEncoderFailed() {
        if (failing_.isEmpty()) QSKIP("software encoder required for synthetic failing encoder chain");
        ImageCopySource source;
        RecordingPipeline pipeline;
        QVERIFY(pipeline.start(options(source, {failing_})));
        QCOMPARE(source.d_->attached, 1); QVERIFY(!source.d_->thread.joinable());
        QVERIFY(!QFileInfo::exists(clip())); QVERIFY(!pipeline.frameClock_.lastKept);
    }
    // #3333: a frame may be stamped up to one period ahead, so the encoder can have one from after the
    // pause already. The first frame after the resume then had the same time, and the muxer threw it
    // away after it was encoded: a decoder that needs it shows nothing until the next key frame.
    void aPauseBehindTheLastFrameLosesNoEncodedFrame() {
        ImageCopySource source;
        RecordingPipeline pipeline;
        const auto error = pipeline.start(options(source, {encoder_}));
        QVERIFY2(!error, qPrintable(error.message));
        PUTGD_TRY_VERIFY(pipeline.video_.passed > 10);
        const auto last = pipeline.video_.lastPassed.load();
        // Exactly 30 frames long, so the first frame after it gets the last one's time to the nanosecond.
        pipeline.timeline_.pause(last);
        pipeline.timeline_.resume(last + GST_SECOND);
        const auto before = pipeline.video_.passed.load();
        PUTGD_TRY_VERIFY(pipeline.video_.passed > before + 10);
        bool stopped = false;
        pipeline.stop([&](Error e, qint64) { stopped = !e; });
        PUTGD_TRY_VERIFY(stopped);
        QCOMPARE(framesIn(clip()), pipeline.video_.passed.load());
    }
    // #3519: modern VA encoders map to vapostproc; legacy vaapih264enc and CPU encoders stay on videoconvert.
    void gpuConverterMatchesHardwareEncoders() {
        QCOMPARE(RecordingPipeline::gpuConverterFor(QStringLiteral("vah264lpenc")), QStringLiteral("vapostproc"));
        QCOMPARE(RecordingPipeline::gpuConverterFor(QStringLiteral("vah264enc")), QStringLiteral("vapostproc"));
        QCOMPARE(RecordingPipeline::gpuConverterFor(QStringLiteral("vaapih264enc")), QString());
        QCOMPARE(RecordingPipeline::gpuConverterFor(QStringLiteral("x264enc")), QString());
        QCOMPARE(RecordingPipeline::gpuConverterFor(QStringLiteral("openh264enc")), QString());
    }
    // #3519: when the GPU converter refuses the stream's format (not-negotiated), the pipeline
    // falls back to CPU videoconvert on the same encoder rather than failing or skipping it.
    void refusedGpuConverterFallsBackToCpuVideoconvert() {
        ImageCopySource source;
        RecordingPipeline pipeline;
        pipeline.gpuConverterOverride_ = QStringLiteral("capsfilter name=vconv caps=video/x-raw,format=GRAY8 ! videoconvert");
        const auto error = pipeline.start(options(source, {encoder_}));
        QVERIFY2(!error, qPrintable(error.message));
        PUTGD_TRY_VERIFY(pipeline.converter() == QStringLiteral("videoconvert") && pipeline.video_.passed > 5);
        QCOMPARE(pipeline.encoder(), encoder_);
        QCOMPARE(pipeline.status()["converter"].toString(), QStringLiteral("videoconvert"));
        bool stopped = false;
        pipeline.stop([&](Error e, qint64) { stopped = !e; });
        PUTGD_TRY_VERIFY(stopped);
        QVERIFY(framesIn(clip()) > 0);
    }
    // #3519: when the GPU converter fails during launch(), launchAny() falls back immediately
    // to CPU videoconvert on the same encoder before start() returns.
    void launchTimeVconvErrorFallsBackToCpuVideoconvert() {
        ImageCopySource source;
        RecordingPipeline pipeline;
        pipeline.gpuConverterOverride_ = QStringLiteral("nonexistent_gpu_converter_3519");
        const auto error = pipeline.start(options(source, {encoder_}));
        QVERIFY2(!error, qPrintable(error.message));
        QCOMPARE(pipeline.encoder(), encoder_);
        QCOMPARE(pipeline.converter(), QStringLiteral("videoconvert"));
        PUTGD_TRY_VERIFY(pipeline.video_.passed > 5);
        bool stopped = false;
        pipeline.stop([&](Error e, qint64) { stopped = !e; });
        PUTGD_TRY_VERIFY(stopped);
        QVERIFY(framesIn(clip()) > 0);
    }
    // #3519: when the GPU converter fails on the first buffer after PLAYING (before any frame is
    // encoded), poll() relaunches with CPU videoconvert on the same encoder.
    void postStartGpuConverterFailureFallsBackToCpuVideoconvert() {
        ImageCopySource source;
        source.d_->gateOpen = false; // hold first frame until start() returns so failure arrives in poll()
        RecordingPipeline pipeline;
        pipeline.gpuConverterOverride_ = QStringLiteral("identity name=vconv error-after=1 ! videoconvert");
        const auto error = pipeline.start(options(source, {encoder_}));
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY(pipeline.gpuConvert_);
        source.d_->gateOpen = true;
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(pipeline.converter() == QStringLiteral("videoconvert") && pipeline.video_.passed > 5, 10000);
        QCOMPARE(pipeline.encoder(), encoder_);
        bool stopped = false;
        pipeline.stop([&](Error e, qint64) { stopped = !e; });
        PUTGD_TRY_VERIFY(stopped);
        QVERIFY(framesIn(clip()) > 0);
    }
    // #3519: on a host with VA-API + vapostproc, the pipeline uses vapostproc, keeps click highlights
    // working alongside the VA surface pool, preserves colorimetry, and honors PUTGD_RECORD_GPU_CONVERT=off.
    void vapostprocConvertsPreservesColorsAndDrawsClicksWhenAvailable() {
        QString vaEncoder;
        for (const char* name : {"vah264lpenc", "vah264enc"}) {
            if (GstElementFactory* f = gst_element_factory_find(name)) { vaEncoder = QString::fromLatin1(name); gst_object_unref(f); break; }
        }
        GstElementFactory* post = gst_element_factory_find("vapostproc");
        if (post) gst_object_unref(post);
        if (vaEncoder.isEmpty() || !post) QSKIP("VA-API encoder or vapostproc not present on this host");

        // 1. GPU path with color chart + click highlight ring.
        {
            ImageCopySource source;
            source.d_->colorChart = true;
            RecordingPipeline pipeline;
            auto opts = options(source, {vaEncoder});
            opts.output = dir_.filePath(QStringLiteral("va_gpu.mkv"));
            const auto error = pipeline.start(opts);
            QVERIFY2(!error, qPrintable(error.message));
            QCOMPARE(pipeline.encoder(), vaEncoder);
            QCOMPARE(pipeline.converter(), QStringLiteral("vapostproc"));
            QCOMPARE(pipeline.status()["converter"].toString(), QStringLiteral("vapostproc"));
            PUTGD_TRY_VERIFY(pipeline.video_.passed > 3);
            pipeline.addClick(QPointF(160, 120), ClickOverlay::Left);
            PUTGD_TRY_VERIFY(pipeline.clicks_.drawn() > 0 && pipeline.video_.passed > 15);
            qint64 durationUs = 0;
            bool stopped = false;
            pipeline.stop([&](Error e, qint64 us) { stopped = !e; durationUs = us; });
            PUTGD_TRY_VERIFY(stopped);
            QVERIFY(durationUs > 0);
            QImage frame;
            AVColorSpace colorspace = AVCOL_SPC_UNSPECIFIED;
            AVColorRange range = AVCOL_RANGE_UNSPECIFIED;
            QVERIFY(decodeFrameRespectingColorimetry(opts.output, frame, colorspace, range));
            QCOMPARE(colorspace, AVCOL_SPC_BT709);
            QCOMPARE(range, AVCOL_RANGE_MPEG);
            QCOMPARE(frame.size(), QSize(320, 240));
            const auto checkPatch = [&](int x, int r, int g, int b) {
                const QColor c = frame.pixelColor(x, 180);
                QVERIFY2(std::abs(c.red() - r) <= 5 && std::abs(c.green() - g) <= 5 && std::abs(c.blue() - b) <= 5,
                         qPrintable(QStringLiteral("patch x=%1 expected (%2,%3,%4) got (%5,%6,%7)")
                                        .arg(x).arg(r).arg(g).arg(b).arg(c.red()).arg(c.green()).arg(c.blue())));
            };
            checkPatch(40, 0, 0, 0);
            checkPatch(120, 128, 128, 128);
            checkPatch(200, 255, 0, 0);
            checkPatch(280, 0, 255, 0);
        }

        // 2. Lab override PUTGD_RECORD_GPU_CONVERT=off forces CPU videoconvert on the same VA encoder.
        {
            qputenv("PUTGD_RECORD_GPU_CONVERT", "off");
            const auto restore = qScopeGuard([] { qunsetenv("PUTGD_RECORD_GPU_CONVERT"); });
            ImageCopySource source;
            RecordingPipeline pipeline;
            auto opts = options(source, {vaEncoder});
            opts.output = dir_.filePath(QStringLiteral("va_cpu_override.mkv"));
            const auto error = pipeline.start(opts);
            QVERIFY2(!error, qPrintable(error.message));
            QCOMPARE(pipeline.encoder(), vaEncoder);
            QCOMPARE(pipeline.converter(), QStringLiteral("videoconvert"));
            PUTGD_TRY_VERIFY(pipeline.video_.passed > 5);
            bool stopped = false;
            pipeline.stop([&](Error e, qint64) { stopped = !e; });
            PUTGD_TRY_VERIFY(stopped);
            QVERIFY(framesIn(opts.output) > 0);
        }
    }
    // #3519: transient startup capture queue widens only above 1080p, respects the
    // 200 MB extra byte ceiling, and backs off when free memory is tight.
    void startupCaptureQueueRespectsSizeAndMemoryBudget() {
        constexpr qint64 kGiB = 1024LL * 1024 * 1024;
        const auto hd = RecordingPipeline::startupCaptureQueue(QSize(1920, 1080), QSize(1920, 1080), 10 * kGiB);
        QCOMPARE(hd.buffers, 3);
        QCOMPARE(hd.maxBytes, 0);
        const auto smallCrop = RecordingPipeline::startupCaptureQueue(QSize(800, 600), QSize(3840, 2160), 10 * kGiB);
        QCOMPARE(smallCrop.buffers, 3);
        QCOMPARE(smallCrop.maxBytes, 0);
        const auto uhd = RecordingPipeline::startupCaptureQueue(QSize(3840, 2160), QSize(3840, 2160), 10 * kGiB);
        QCOMPARE(uhd.buffers, 9);
        QCOMPARE(uhd.maxBytes, 9LL * 3840 * 2160 * 4);
        QVERIFY(uhd.maxBytes - 3LL * 3840 * 2160 * 4 <= 200'000'000);
        const auto nearUhd = RecordingPipeline::startupCaptureQueue(QSize(3600, 2000), QSize(3840, 2160), 10 * kGiB);
        QCOMPARE(nearUhd.buffers, 9);
        QCOMPARE(nearUhd.maxBytes, 9LL * 3840 * 2160 * 4);
        const auto fiveK = RecordingPipeline::startupCaptureQueue(QSize(5120, 2880), QSize(5120, 2880), 10 * kGiB);
        QCOMPARE(fiveK.buffers, 6);
        QVERIFY(fiveK.maxBytes - 3LL * 5120 * 2880 * 4 <= 200'000'000);
        const auto unknownMem = RecordingPipeline::startupCaptureQueue(QSize(3840, 2160), QSize(3840, 2160), -1);
        QCOMPARE(unknownMem.buffers, 3);
        QCOMPARE(unknownMem.maxBytes, 0);
        const auto lowMem = RecordingPipeline::startupCaptureQueue(QSize(3840, 2160), QSize(3840, 2160), 800LL * 1024 * 1024);
        QCOMPARE(lowMem.buffers, 3);
        QCOMPARE(lowMem.maxBytes, 0);
        const auto tightMem = RecordingPipeline::startupCaptureQueue(QSize(3840, 2160), QSize(3840, 2160), 1400LL * 1024 * 1024);
        QVERIFY(tightMem.buffers > 3 && tightMem.buffers < 9);
        QVERIFY(tightMem.maxBytes - 3LL * 3840 * 2160 * 4 <= 200'000'000);
    }
    // #3519: PipeWire startup widening reads real negotiated caps (so GNOME 4K at 200%
    // scale still widens despite a 1920x1080 logical rect), applies once, and leaves small crops at 3.
    void negotiatedCapsWidenPipeWireQueue() {
        auto runCaps = [](const QSize& capsSize, const QSize& cropSize, guint& outBuffers, guint& outBytes) {
            GstElement* cq = gst_element_factory_make("queue", "cq");
            QVERIFY(cq);
            g_object_set(cq, "max-size-buffers", guint(3), "max-size-bytes", guint(0), nullptr);
            RecordingPipeline::CaptureQueueProbe state;
            state.queue = cq;
            state.cropSize = cropSize;
            GstCaps* caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "BGRA",
                                                "width", G_TYPE_INT, capsSize.width(),
                                                "height", G_TYPE_INT, capsSize.height(), nullptr);
            GstEvent* event = gst_event_new_caps(caps);
            GstPadProbeInfo info{};
            info.type = GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM;
            info.data = event;
            RecordingPipeline::widenCaptureQueue(nullptr, &info, &state);
            g_object_get(cq, "max-size-buffers", &outBuffers, "max-size-bytes", &outBytes, nullptr);
            gst_event_unref(event);
            gst_caps_unref(caps);
            gst_object_unref(cq);
        };
        guint buffers = 0, bytes = 0;
        runCaps(QSize(3840, 2160), QSize(), buffers, bytes);
        QVERIFY2(buffers > 3 && buffers <= 9, qPrintable(QStringLiteral("expected 4K caps to widen cq, got %1").arg(buffers)));
        QCOMPARE(qint64(bytes), qint64(buffers) * 3840 * 2160 * 4);
        guint cropBuffers = 0, cropBytes = 0;
        runCaps(QSize(3840, 2160), QSize(800, 600), cropBuffers, cropBytes);
        QCOMPARE(cropBuffers, guint(3));
        QCOMPARE(cropBytes, guint(0));
    }
    // #3519: when the first frame arrives well after PLAYING (as on a slow PipeWire
    // negotiation), frame 0 stays at t=0 (so early audio is never trimmed) while the
    // initial GAP backfill burst between 0 and the first live change is skipped.
    void lateFirstFrameDoesNotBackfillDuplicates() {
        ImageCopySource source;
        source.d_->gateOpen = false;
        RecordingPipeline pipeline;
        const auto error = pipeline.start(options(source, {encoder_}));
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY2(pipeline.runningTime() >= 500'000'000, "pipeline did not wait past 500 ms before first frame");
        source.d_->gateOpen = true;
        PUTGD_TRY_VERIFY(pipeline.video_.passed > 10);
        QCOMPARE(pipeline.video_.firstPassed.load(), 0);
        QVERIFY2(pipeline.repeatSkip_.skipped.load() >= 10,
                 qPrintable(QStringLiteral("expected initial GAP backfill to be skipped, got %1").arg(pipeline.repeatSkip_.skipped.load())));
        QVERIFY(!pipeline.repeatSkip_.startupGap.load());
        bool stopped = false;
        pipeline.stop([&](Error e, qint64) { stopped = !e; });
        PUTGD_TRY_VERIFY(stopped);
        QCOMPARE(framesIn(clip()), pipeline.video_.passed.load());
    }
};
}
QTEST_GUILESS_MAIN(putgd::record::RecordingImageCopyStart)
#include "test_recording_image_copy_start.moc"
