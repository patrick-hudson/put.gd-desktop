#include "record/ImageCopySource.h"
#include "record/RecordingPipeline.h"
#include "fixtures/Waits.h"
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>
#include <gst/app/gstappsrc.h>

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
    qint64 clipTimeAtAttach = -1;  // how long the clip had been running when the pictures started
    void run() {
        for (guint8 shade = 0; !stopping; shade += 7) {
            GstBuffer* buffer = gst_buffer_new_allocate(nullptr, 320 * 240 * 4, nullptr);
            gst_buffer_memset(buffer, 0, shade, 320 * 240 * 4);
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
private slots:
    void initTestCase() {
        gst_init(nullptr, nullptr);
        for (const char* name : {"x264enc", "openh264enc"}) if (GstElementFactory* factory = encoder_.isEmpty() ? gst_element_factory_find(name) : nullptr) { encoder_ = name; gst_object_unref(factory); }
        QVERIFY2(!encoder_.isEmpty(), "no software H.264 encoder");
        // Starts like any other, then fails on its first picture.
        failing_ = "identity error-after=1 ! " + encoder_;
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
        ImageCopySource source;
        RecordingPipeline pipeline;
        QVERIFY(pipeline.start(options(source, {failing_})));
        QCOMPARE(source.d_->attached, 1); QVERIFY(!source.d_->thread.joinable());
        QVERIFY(!QFileInfo::exists(clip())); QVERIFY(!pipeline.frameClock_.lastKept);
    }
};
}
QTEST_GUILESS_MAIN(putgd::record::RecordingImageCopyStart)
#include "test_recording_image_copy_start.moc"
