// Which pictures an area recording asks a compositor for (#3505): on Hyprland the area alone, on a monitor that is neither
// scaled nor turned, and everywhere else the whole monitor. The compositor is a small one of the test's own, in a thread: a
// real one can't be told to fail a copy, invert a frame, or lose its monitor at a given moment.
#include "record/ImageCopySource.h"
#include "record/SourceDescription.h"
#include "fixtures/Waits.h"
#include <QElapsedTimer>
#include <QImage>
#include <QTemporaryDir>
#include <QTest>
#include <QTransform>
#include <atomic>
#include <cstring>
#include <functional>
#include <gst/app/gstappsink.h>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>
#include <wayland-server.h>
#include "ext-image-capture-source-v1-server-protocol.h"
#include "ext-image-copy-capture-v1-server-protocol.h"
#include "wlr-screencopy-unstable-v1-server-protocol.h"

using namespace putgd;
using namespace putgd::record;
namespace {
constexpr QSize screen(640, 400);
const QRect defaultArea(100, 60, 200, 120);
// Every pixel of the screen encodes its (x, y) coordinates.
uint32_t pixelAt(int x, int y) { return 0xff000000u | uint32_t(x) << 12 | uint32_t(y); }
void destroyed(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }
const wl_interface hyprlandOnly{"hyprland_test_v1", 1, 0, nullptr, 0, nullptr};

struct Setup {
    bool hyprland = true;
    int screencopyVersion = 3; // 0 disables wlr-screencopy
    int transform = WL_OUTPUT_TRANSFORM_NORMAL;
    int outputScale = 1;
    uint32_t format = WL_SHM_FORMAT_ARGB8888;
    QSize forcedAreaSize; // if valid, overrides the requested area size in buffer offer
    QSize wholeBufferSize; // if valid, overrides screen in ext-image-copy-capture buffer_size
    std::optional<int> wholeFrameTransform; // if set, overrides transform sent on whole frames (-1 omits the event)
    bool holdAfterFirstFrame = false; // in one session, wait for draw() after delivering its first whole frame
    int failWholeConstraints = 0; // fail this many whole frames with BUFFER_CONSTRAINTS and switch to resizedWholeSize
    QSize resizedWholeSize;
    bool failAreaOpen = false; // send failed instead of buffer_done
    bool failAreaCopy = false; // send failed when copy() is called
    bool yInvert = false;      // send Y_INVERT flag and fill rows bottom-to-top
};

// Inverse of waylandUpright(): encodes upright (ux, uy) pixel coordinates into the raw buffer orientation
// so that waylandUpright(raw, transform) reconstructs pixelAt(ux, uy) at every pixel.
QImage encodeRawBuffer(QSize uprightSize, int transform) {
    QImage upright(uprightSize, QImage::Format_ARGB32);
    for (int y = 0; y < uprightSize.height(); ++y) {
        auto* row = reinterpret_cast<uint32_t*>(upright.scanLine(y));
        for (int x = 0; x < uprightSize.width(); ++x) row[x] = pixelAt(x, y);
    }
    if (transform == WL_OUTPUT_TRANSFORM_NORMAL || transform > WL_OUTPUT_TRANSFORM_FLIPPED_270) return upright;
    QImage raw = transform >= WL_OUTPUT_TRANSFORM_FLIPPED ? upright.mirrored(true, false) : upright;
    const int inverseQuarter = (4 - (transform % 4)) % 4;
    if (inverseQuarter) {
        QTransform turn;
        turn.rotate(90.0 * inverseQuarter);
        raw = raw.transformed(turn);
    }
    return raw.convertToFormat(QImage::Format_ARGB32);
}

// Runs in its own thread; everything but the atomics belongs to it.
class Compositor {
public:
    explicit Compositor(const Setup& setup) : setup_(setup) {
        display_ = wl_display_create();
        wl_display_init_shm(display_);
        ready_ = wl_display_add_socket(display_, "area") == 0;
        output_ = wl_global_create(display_, &wl_output_interface, 4, this, [](wl_client* client, void* data, uint32_t version, uint32_t id) {
            static const struct wl_output_interface calls = {destroyed};
            const auto* self = static_cast<Compositor*>(data);
            auto* output = wl_resource_create(client, &wl_output_interface, int(version), id);
            wl_resource_set_implementation(output, &calls, nullptr, nullptr);
            wl_output_send_geometry(output, 0, 0, 0, 0, 0, "", "", self->setup_.transform);
            wl_output_send_mode(output, 0, 1024, 768, 60000);
            wl_output_send_mode(output, WL_OUTPUT_MODE_CURRENT, screen.width(), screen.height(), 60000);
            wl_output_send_scale(output, self->setup_.outputScale);
            wl_output_send_name(output, "TEST-1");
            wl_output_send_done(output);
        });
        wl_global_create(display_, &ext_output_image_capture_source_manager_v1_interface, 1, this, [](wl_client* client, void*, uint32_t, uint32_t id) {
            static const struct ext_output_image_capture_source_manager_v1_interface calls = {
                [](wl_client* client, wl_resource*, uint32_t id, wl_resource*) {
                    static const struct ext_image_capture_source_v1_interface calls = {destroyed};
                    wl_resource_set_implementation(wl_resource_create(client, &ext_image_capture_source_v1_interface, 1, id), &calls, nullptr, nullptr);
                }, destroyed};
            wl_resource_set_implementation(wl_resource_create(client, &ext_output_image_capture_source_manager_v1_interface, 1, id), &calls, nullptr, nullptr);
        });
        wl_global_create(display_, &ext_image_copy_capture_manager_v1_interface, 1, this, [](wl_client* client, void* self, uint32_t, uint32_t id) {
            static const struct ext_image_copy_capture_manager_v1_interface calls = {openSession, [](wl_client*, wl_resource*, uint32_t, wl_resource*, wl_resource*) {}, destroyed};
            wl_resource_set_implementation(wl_resource_create(client, &ext_image_copy_capture_manager_v1_interface, 1, id), &calls, self, nullptr);
        });
        if (setup_.screencopyVersion > 0) {
            wl_global_create(display_, &zwlr_screencopy_manager_v1_interface, setup_.screencopyVersion, this, [](wl_client* client, void* self, uint32_t version, uint32_t id) {
                static const struct zwlr_screencopy_manager_v1_interface calls = {[](wl_client*, wl_resource*, uint32_t, int32_t, wl_resource*) {}, openArea, destroyed};
                wl_resource_set_implementation(wl_resource_create(client, &zwlr_screencopy_manager_v1_interface, int(version), id), &calls, self, nullptr);
            });
        }
        if (setup_.hyprland) wl_global_create(display_, &hyprlandOnly, 1, this, [](wl_client*, void*, uint32_t, uint32_t) {});
        thread_ = std::thread([this] {
            while (!stop_) {
                wl_event_loop_dispatch(wl_display_get_event_loop(display_), 5);
                std::vector<std::function<void()>> todo;
                { std::lock_guard guard(lock_); todo.swap(todo_); }
                for (auto& one : todo) one();
                wl_display_flush_clients(display_);
            }
        });
    }
    ~Compositor() {
        stop_ = true;
        thread_.join();
        wl_display_destroy_clients(display_);
        wl_display_destroy(display_);
    }
    bool ready() const { return ready_; }
    // The screen changed: a copy that waits for that is made now.
    void draw() { later([this] { if (waits_) copied(); if (wholeWaitingFrame_) deliverWhole(wholeWaitingFrame_); }); }
    void resize(QSize size) { later([this, size] { size_ = size; if (waits_) failed(); }); }
    void loseMonitor() { later([this] { if (waits_) failed(); wl_global_remove(output_); }); }

    std::atomic_int wholeSessions{0}, wholeFrames{0}, areaFrames{0}, atOnce{0}, onChange{0}, cursors{0}, failNext{0};

private:
    static Compositor* of(wl_resource* resource) { return static_cast<Compositor*>(wl_resource_get_user_data(resource)); }
    void later(std::function<void()> one) { std::lock_guard guard(lock_); todo_.push_back(std::move(one)); }
    static void openSession(wl_client* client, wl_resource* manager, uint32_t id, wl_resource*, uint32_t) {
        static const struct ext_image_copy_capture_session_v1_interface calls = {openWholeFrame, destroyed};
        auto* self = of(manager);
        ++self->wholeSessions;
        self->wholeSessionFrames_ = 0;
        self->wholeWaitingFrame_ = nullptr;
        auto* session = wl_resource_create(client, &ext_image_copy_capture_session_v1_interface, 1, id);
        self->wholeSession_ = session;
        wl_resource_set_implementation(session, &calls, self, [](wl_resource* resource) {
            auto* self = of(resource);
            if (self->wholeSession_ == resource) self->wholeSession_ = nullptr;
        });
        const QSize bufferSize = self->wholeSize_.isValid() ? self->wholeSize_
            : (self->setup_.wholeBufferSize.isValid() ? self->setup_.wholeBufferSize : screen);
        self->wholeSize_ = bufferSize;
        ext_image_copy_capture_session_v1_send_buffer_size(session, uint32_t(bufferSize.width()), uint32_t(bufferSize.height()));
        ext_image_copy_capture_session_v1_send_shm_format(session, WL_SHM_FORMAT_XRGB8888);
        ext_image_copy_capture_session_v1_send_done(session);
    }
    void deliverWhole(wl_resource* frame) {
        wholeWaitingFrame_ = nullptr;
        auto* shm = wl_shm_buffer_get(wholeBuffer_);
        if (!shm) { ext_image_copy_capture_frame_v1_send_failed(frame, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_UNKNOWN); return; }
        const int w = wl_shm_buffer_get_width(shm), h = wl_shm_buffer_get_height(shm);
        if (w != wholeSize_.width() || h != wholeSize_.height()) {
            ext_image_copy_capture_frame_v1_send_failed(frame, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS);
            return;
        }
        const int sentTransform = setup_.wholeFrameTransform.value_or(setup_.transform);
        const int effectiveTransform = sentTransform >= 0 ? sentTransform : WL_OUTPUT_TRANSFORM_NORMAL;
        const QSize uprightSize = (effectiveTransform % 2) ? QSize(h, w) : QSize(w, h);
        const QImage raw = encodeRawBuffer(uprightSize, effectiveTransform);
        wl_shm_buffer_begin_access(shm);
        auto* pixels = static_cast<uint32_t*>(wl_shm_buffer_get_data(shm));
        for (int y = 0; y < h; ++y) std::memcpy(pixels + size_t(y) * size_t(w), raw.constScanLine(y), size_t(w) * 4);
        wl_shm_buffer_end_access(shm);
        ++wholeFrames;
        ++wholeSessionFrames_;
        if (sentTransform >= 0) ext_image_copy_capture_frame_v1_send_transform(frame, uint32_t(sentTransform));
        ext_image_copy_capture_frame_v1_send_presentation_time(frame, 0, 1, 0);
        ext_image_copy_capture_frame_v1_send_ready(frame);
    }
    static void openWholeFrame(wl_client* client, wl_resource* session, uint32_t id) {
        static const struct ext_image_copy_capture_frame_v1_interface calls = {
            destroyed,
            [](wl_client*, wl_resource* frame, wl_resource* buffer) { of(frame)->wholeBuffer_ = buffer; },
            [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {},
            [](wl_client*, wl_resource* frame) {
                auto* self = of(frame);
                if (self->wholeConstraintsToFail_ > 0) {
                    --self->wholeConstraintsToFail_;
                    if (self->setup_.resizedWholeSize.isValid()) self->wholeSize_ = self->setup_.resizedWholeSize;
                    ext_image_copy_capture_frame_v1_send_failed(frame, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS);
                    if (self->wholeSession_) {
                        ext_image_copy_capture_session_v1_send_buffer_size(self->wholeSession_, uint32_t(self->wholeSize_.width()), uint32_t(self->wholeSize_.height()));
                        ext_image_copy_capture_session_v1_send_shm_format(self->wholeSession_, WL_SHM_FORMAT_XRGB8888);
                        ext_image_copy_capture_session_v1_send_done(self->wholeSession_);
                    }
                    return;
                }
                if (self->setup_.holdAfterFirstFrame && self->wholeSessionFrames_ >= 1) {
                    self->wholeWaitingFrame_ = frame;
                    return;
                }
                self->deliverWhole(frame);
            }};
        auto* self = of(session);
        auto* frame = wl_resource_create(client, &ext_image_copy_capture_frame_v1_interface, 1, id);
        wl_resource_set_implementation(frame, &calls, self, [](wl_resource* resource) {
            auto* self = of(resource);
            if (self->wholeWaitingFrame_ == resource) self->wholeWaitingFrame_ = nullptr;
        });
    }
    static void openArea(wl_client* client, wl_resource* manager, uint32_t id, int32_t cursor, wl_resource*, int32_t x, int32_t y, int32_t width, int32_t height) {
        static const struct zwlr_screencopy_frame_v1_interface calls = {
            [](wl_client*, wl_resource* frame, wl_resource* buffer) {
                auto* self = of(frame);
                ++self->atOnce;
                self->buffer_ = buffer;
                if (self->setup_.failAreaCopy) { self->failed(); return; }
                self->copied();
            },
            destroyed,
            [](wl_client*, wl_resource* frame, wl_resource* buffer) { auto* self = of(frame); ++self->onChange; self->buffer_ = buffer; self->waits_ = true; }};
        auto* self = of(manager);
        ++self->areaFrames;
        self->cursors += cursor;
        if (self->size_.isEmpty()) self->size_ = self->setup_.forcedAreaSize.isValid() ? self->setup_.forcedAreaSize : QSize(width, height);
        self->from_ = QPoint(x, y);
        self->waits_ = false;
        self->frame_ = wl_resource_create(client, &zwlr_screencopy_frame_v1_interface, wl_resource_get_version(manager), id);
        wl_resource_set_implementation(self->frame_, &calls, self, [](wl_resource* resource) { auto* self = of(resource); if (self->frame_ == resource) { self->frame_ = nullptr; self->waits_ = false; } });
        if (self->setup_.failAreaOpen || self->failNext > 0) { if (self->failNext > 0) --self->failNext; self->failed(); return; }
        const auto size = self->size_;
        zwlr_screencopy_frame_v1_send_buffer(self->frame_, self->setup_.format, uint32_t(size.width()), uint32_t(size.height()), uint32_t(size.width()) * 4);
        zwlr_screencopy_frame_v1_send_buffer_done(self->frame_);
    }
    void copied() {
        waits_ = false;
        auto* shm = wl_shm_buffer_get(buffer_);
        if (!shm || wl_shm_buffer_get_width(shm) != size_.width() || wl_shm_buffer_get_height(shm) != size_.height()) { failed(); return; }
        wl_shm_buffer_begin_access(shm);
        auto* pixels = static_cast<uint32_t*>(wl_shm_buffer_get_data(shm));
        for (int y = 0; y < size_.height(); ++y) {
            const int srcY = setup_.yInvert ? (size_.height() - 1 - y) : y;
            for (int x = 0; x < size_.width(); ++x) *pixels++ = pixelAt(from_.x() + x, from_.y() + srcY);
        }
        wl_shm_buffer_end_access(shm);
        zwlr_screencopy_frame_v1_send_flags(frame_, setup_.yInvert ? ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT : 0);
        zwlr_screencopy_frame_v1_send_ready(frame_, 0, 1, 0);
    }
    void failed() { waits_ = false; zwlr_screencopy_frame_v1_send_failed(frame_); }

    const Setup setup_;
    QSize size_, wholeSize_;
    QPoint from_;
    int wholeSessionFrames_ = 0;
    int wholeConstraintsToFail_ = setup_.failWholeConstraints;
    bool waits_ = false, ready_ = false;
    wl_display* display_ = nullptr;
    wl_global* output_ = nullptr;
    wl_resource *frame_ = nullptr, *buffer_ = nullptr, *wholeBuffer_ = nullptr, *wholeSession_ = nullptr, *wholeWaitingFrame_ = nullptr;
    std::atomic_bool stop_{false};
    std::mutex lock_;
    std::vector<std::function<void()>> todo_;
    std::thread thread_;
};

// The recording's end of it: the source's pictures as the pipeline gets them, and why they ended.
class Stream {
public:
    explicit Stream(ImageCopySource& source) : source_(source) {
        pipeline_ = gst_parse_launch((imageCopySourceDescription(source.caps()) + " ! appsink name=out sync=false max-buffers=8").toUtf8().constData(), nullptr);
        out_ = gst_bin_get_by_name(GST_BIN(pipeline_), "out");
        gst_element_set_state(pipeline_, GST_STATE_PLAYING);
        auto* in = gst_bin_get_by_name(GST_BIN(pipeline_), "src");
        source_.attach(in, [this](Error error) { std::lock_guard guard(lock_); ended_ = std::move(error); });
        gst_object_unref(in);
    }
    ~Stream() {
        source_.stop();
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        gst_object_unref(out_);
        gst_object_unref(pipeline_);
    }
    struct Picture { QImage image; quint64 session = 0; };
    std::optional<Picture> next(int ms = 5000) {
        auto* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(out_), GstClockTime(ms) * GST_MSECOND);
        if (!sample) return {};
        int width = 0, height = 0;
        const auto* format = gst_caps_get_structure(gst_sample_get_caps(sample), 0);
        gst_structure_get_int(format, "width", &width);
        gst_structure_get_int(format, "height", &height);
        auto* buffer = gst_sample_get_buffer(sample);
        Picture picture{QImage(width, height, QImage::Format_ARGB32), GST_BUFFER_OFFSET(buffer)};
        gst_buffer_extract(buffer, 0, picture.image.bits(), gsize(picture.image.sizeInBytes()));
        gst_sample_unref(sample);
        return picture;
    }
    QString ended() { std::lock_guard guard(lock_); return ended_.code; }

private:
    ImageCopySource& source_;
    GstElement *pipeline_ = nullptr, *out_ = nullptr;
    std::mutex lock_;
    Error ended_;
};
}

class RecordingAreaCopyTest : public QObject {
    Q_OBJECT
    QTemporaryDir runtime_{QStringLiteral("/tmp/pga-XXXXXX")};
    static ImageCopySource::Target target(QRect area = defaultArea, QSize logical = screen) { return {false, "TEST-1", area, logical}; }
private slots:
    void initTestCase() {
        QVERIFY(runtime_.isValid());
        qputenv("XDG_RUNTIME_DIR", runtime_.path().toUtf8());
        qputenv("WAYLAND_DISPLAY", "area");
        qunsetenv("WAYLAND_SOCKET");
        gst_init(nullptr, nullptr);
    }
    void hyprlandCopiesTheAreaAlone() {
        Compositor compositor({});
        QVERIFY(compositor.ready());
        ImageCopySource source;
        QSize size;
        const auto error = source.open(target(), &size, nullptr);
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY(source.copiesArea());
        QCOMPARE(size, defaultArea.size());
        Stream stream(source);
        auto picture = stream.next();
        QVERIFY(picture);
        QCOMPARE(picture->image.size(), defaultArea.size());
        QCOMPARE(picture->image.pixel(0, 0), QRgb(pixelAt(defaultArea.left(), defaultArea.top())));
        QCOMPARE(picture->image.pixel(defaultArea.width() - 1, defaultArea.height() - 1), QRgb(pixelAt(defaultArea.right(), defaultArea.bottom())));
        // One probe copy at open + one initial streaming copy, then copy_with_damage for subsequent frames.
        PUTGD_TRY_COMPARE(int(compositor.onChange), 1);
        QCOMPARE(int(compositor.atOnce), 2);
        compositor.draw();
        QVERIFY(stream.next());
        PUTGD_TRY_COMPARE(int(compositor.onChange), 2);
        QCOMPARE(int(compositor.atOnce), 2);
        // The pointer is in every picture, and nothing copied the whole monitor.
        QCOMPARE(int(compositor.cursors), int(compositor.areaFrames));
        QCOMPARE(int(compositor.wholeSessions), 0);
    }
    void edgeAndOddAreasCopyExactPixels_data() {
        QTest::addColumn<QRect>("area");
        QTest::newRow("top-left edge") << QRect(0, 0, 200, 120);
        QTest::newRow("bottom-right edge") << QRect(440, 280, 200, 120);
        QTest::newRow("odd dimensions") << QRect(101, 61, 201, 121);
    }
    void edgeAndOddAreasCopyExactPixels() {
        QFETCH(QRect, area);
        Compositor compositor({});
        QVERIFY(compositor.ready());
        ImageCopySource source;
        QSize size;
        const auto error = source.open(target(area), &size, nullptr);
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY(source.copiesArea());
        QCOMPARE(size, area.size());
        Stream stream(source);
        auto picture = stream.next();
        QVERIFY(picture);
        QCOMPARE(picture->image.size(), area.size());
        QCOMPARE(picture->image.pixel(0, 0), QRgb(pixelAt(area.left(), area.top())));
        QCOMPARE(picture->image.pixel(area.width() - 1, 0), QRgb(pixelAt(area.right(), area.top())));
        QCOMPARE(picture->image.pixel(0, area.height() - 1), QRgb(pixelAt(area.left(), area.bottom())));
        QCOMPARE(picture->image.pixel(area.width() - 1, area.height() - 1), QRgb(pixelAt(area.right(), area.bottom())));
        QCOMPARE(int(compositor.wholeSessions), 0);
    }
    void cursorHiddenOmitsOverlayCursor() {
        Compositor compositor({});
        QVERIFY(compositor.ready());
        ImageCopySource source;
        QVERIFY(!source.open(target(), nullptr, nullptr, nullptr, false, nullptr, true));
        QVERIFY(source.copiesArea());
        Stream stream(source);
        QVERIFY(stream.next());
        QCOMPARE(int(compositor.cursors), 0);
        QCOMPARE(int(compositor.wholeSessions), 0);
    }
    void yInvertedFramesAreTurnedUpright() {
        Setup setup;
        setup.yInvert = true;
        Compositor compositor(setup);
        QVERIFY(compositor.ready());
        ImageCopySource source;
        QVERIFY(!source.open(target(), nullptr, nullptr));
        QVERIFY(source.copiesArea());
        Stream stream(source);
        auto picture = stream.next();
        QVERIFY(picture);
        QCOMPARE(picture->image.size(), defaultArea.size());
        QCOMPARE(picture->image.pixel(0, 0), QRgb(pixelAt(defaultArea.left(), defaultArea.top())));
        QCOMPARE(picture->image.pixel(defaultArea.width() - 1, 0), QRgb(pixelAt(defaultArea.right(), defaultArea.top())));
        QCOMPARE(picture->image.pixel(0, defaultArea.height() - 1), QRgb(pixelAt(defaultArea.left(), defaultArea.bottom())));
        QCOMPARE(picture->image.pixel(defaultArea.width() - 1, defaultArea.height() - 1), QRgb(pixelAt(defaultArea.right(), defaultArea.bottom())));
    }
    void everythingElseCopiesTheMonitor_data() {
        QTest::addColumn<bool>("hyprland");
        QTest::addColumn<int>("screencopyVersion");
        QTest::addColumn<int>("transform");
        QTest::addColumn<int>("outputScale");
        QTest::addColumn<uint>("format");
        QTest::addColumn<QRect>("area");
        QTest::addColumn<QSize>("logical");
        QTest::addColumn<QSize>("forcedAreaSize");
        QTest::addColumn<bool>("failOpen");
        QTest::addColumn<bool>("failCopy");
        QTest::addColumn<bool>("asked");
        QTest::newRow("another compositor")      << false << 3 << 0 << 1 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << screen << QSize() << false << false << false;
        QTest::newRow("no wlr-screencopy")       << true  << 0 << 0 << 1 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << screen << QSize() << false << false << false;
        QTest::newRow("wlr-screencopy v2")       << true  << 2 << 0 << 1 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << screen << QSize() << false << false << false;
        QTest::newRow("fractional scale")        << true  << 3 << 0 << 1 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << QSize(512, 320) << QSize() << false << false << false;
        QTest::newRow("integer scale")           << true  << 3 << 0 << 2 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << screen << QSize() << false << false << false;
        QTest::newRow("monitor rotated 90")      << true  << 3 << int(WL_OUTPUT_TRANSFORM_90) << 1 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << screen.transposed() << QSize() << false << false << false;
        QTest::newRow("monitor rotated 180")     << true  << 3 << int(WL_OUTPUT_TRANSFORM_180) << 1 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << screen << QSize() << false << false << false;
        QTest::newRow("whole monitor as region") << true  << 3 << 0 << 1 << uint(WL_SHM_FORMAT_ARGB8888) << QRect(QPoint(), screen) << screen << QSize() << false << false << false;
        QTest::newRow("unusable format")         << true  << 3 << 0 << 1 << uint(WL_SHM_FORMAT_XBGR2101010) << defaultArea << screen << QSize() << false << false << true;
        QTest::newRow("unexpected area size")    << true  << 3 << 0 << 1 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << screen << QSize(180, 100) << false << false << true;
        QTest::newRow("area open fails")         << true  << 3 << 0 << 1 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << screen << QSize() << true  << false << true;
        QTest::newRow("area copy fails")         << true  << 3 << 0 << 1 << uint(WL_SHM_FORMAT_ARGB8888) << defaultArea << screen << QSize() << false << true  << true;
    }
    void everythingElseCopiesTheMonitor() {
        QFETCH(bool, hyprland);
        QFETCH(int, screencopyVersion);
        QFETCH(int, transform);
        QFETCH(int, outputScale);
        QFETCH(uint, format);
        QFETCH(QRect, area);
        QFETCH(QSize, logical);
        QFETCH(QSize, forcedAreaSize);
        QFETCH(bool, failOpen);
        QFETCH(bool, failCopy);
        QFETCH(bool, asked);
        Setup setup;
        setup.hyprland = hyprland;
        setup.screencopyVersion = screencopyVersion;
        setup.transform = transform;
        setup.outputScale = outputScale;
        setup.format = format;
        setup.forcedAreaSize = forcedAreaSize;
        setup.failAreaOpen = failOpen;
        setup.failAreaCopy = failCopy;
        Compositor compositor(setup);
        QVERIFY(compositor.ready());
        ImageCopySource source;
        QSize size;
        const auto error = source.open(target(area, logical), &size, nullptr);
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY(!source.copiesArea());
        QCOMPARE(size, transform % 2 ? screen.transposed() : screen);
        // Rotated outputs probe one frame on the initial session and reopen a fresh session for streaming.
        QCOMPARE(int(compositor.wholeSessions), transform == WL_OUTPUT_TRANSFORM_NORMAL ? 1 : 2);
        QCOMPARE(int(compositor.areaFrames), asked ? 1 : 0);
        // Confirm the fallback stream actually delivers whole-output frames without error.
        Stream stream(source);
        auto picture = stream.next();
        QVERIFY(picture);
        QCOMPARE(picture->image.size(), size);
        QCOMPARE(stream.ended(), QString());
        QVERIFY(compositor.wholeFrames >= 1);
    }
    // #3686: rotated outputs report upright size and orientation from the compositor's actual frame,
    // whether the compositor delivers upright buffers (Hyprland >= 0.57, frame.transform = NORMAL) or
    // raw panel buffers (labwc / Hyprland <= 0.56, frame.transform = wl_output.transform), for both
    // full-monitor and region targets, and still deliver immediately on a still desktop.
    void rotatedOutputUsesActualFrameTransform_data() {
        QTest::addColumn<int>("outputTransform");
        QTest::addColumn<QSize>("bufferSize");
        QTest::addColumn<int>("frameTransform");
        QTest::addColumn<bool>("areaTarget");
        QTest::addColumn<QSize>("expectedUpright");
        const QSize portrait = screen.transposed(); // 400x640
        // Upright-delivering compositor (Hyprland 0.57): buffer_size is already upright, frame.transform = 0.
        QTest::newRow("upright 0 full")     << int(WL_OUTPUT_TRANSFORM_NORMAL) << screen   << int(WL_OUTPUT_TRANSFORM_NORMAL) << false << screen;
        QTest::newRow("upright 90 full")    << int(WL_OUTPUT_TRANSFORM_90)     << portrait << int(WL_OUTPUT_TRANSFORM_NORMAL) << false << portrait;
        QTest::newRow("upright 90 area")    << int(WL_OUTPUT_TRANSFORM_90)     << portrait << int(WL_OUTPUT_TRANSFORM_NORMAL) << true  << portrait;
        QTest::newRow("upright 180 full")   << int(WL_OUTPUT_TRANSFORM_180)    << screen   << int(WL_OUTPUT_TRANSFORM_NORMAL) << false << screen;
        QTest::newRow("upright 180 area")   << int(WL_OUTPUT_TRANSFORM_180)    << screen   << int(WL_OUTPUT_TRANSFORM_NORMAL) << true  << screen;
        QTest::newRow("upright 270 full")   << int(WL_OUTPUT_TRANSFORM_270)    << portrait << int(WL_OUTPUT_TRANSFORM_NORMAL) << false << portrait;
        QTest::newRow("upright 270 area")   << int(WL_OUTPUT_TRANSFORM_270)    << portrait << int(WL_OUTPUT_TRANSFORM_NORMAL) << true  << portrait;
        // Compositor omitting frame.transform when NORMAL must not fall back to wl_output.transform.
        QTest::newRow("omitted 90 full")    << int(WL_OUTPUT_TRANSFORM_90)     << portrait << -1                                << false << portrait;
        QTest::newRow("omitted 180 full")   << int(WL_OUTPUT_TRANSFORM_180)    << screen   << -1                                << false << screen;
        // Raw-buffer compositor (labwc / older Hyprland): buffer_size is raw panel, frame.transform = outputTransform.
        QTest::newRow("raw 90 full")        << int(WL_OUTPUT_TRANSFORM_90)         << screen << int(WL_OUTPUT_TRANSFORM_90)         << false << portrait;
        QTest::newRow("raw 90 area")        << int(WL_OUTPUT_TRANSFORM_90)         << screen << int(WL_OUTPUT_TRANSFORM_90)         << true  << portrait;
        QTest::newRow("raw 180 full")       << int(WL_OUTPUT_TRANSFORM_180)        << screen << int(WL_OUTPUT_TRANSFORM_180)        << false << screen;
        QTest::newRow("raw 270 full")       << int(WL_OUTPUT_TRANSFORM_270)        << screen << int(WL_OUTPUT_TRANSFORM_270)        << false << portrait;
        QTest::newRow("raw flipped-90")     << int(WL_OUTPUT_TRANSFORM_FLIPPED_90) << screen << int(WL_OUTPUT_TRANSFORM_FLIPPED_90) << false << portrait;
    }
    void rotatedOutputUsesActualFrameTransform() {
        QFETCH(int, outputTransform);
        QFETCH(QSize, bufferSize);
        QFETCH(int, frameTransform);
        QFETCH(bool, areaTarget);
        QFETCH(QSize, expectedUpright);
        Setup setup;
        setup.transform = outputTransform;
        setup.wholeBufferSize = bufferSize;
        setup.wholeFrameTransform = frameTransform;
        setup.holdAfterFirstFrame = true;
        Compositor compositor(setup);
        QVERIFY(compositor.ready());
        ImageCopySource source;
        QSize size;
        const QRect area = areaTarget ? QRect(40, 40, 200, 120) : QRect();
        const auto error = source.open(target(area, expectedUpright), &size, nullptr);
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY(!source.copiesArea());
        QCOMPARE(size, expectedUpright);
        QVERIFY2(source.caps().contains(QStringLiteral("width=%1,height=%2").arg(expectedUpright.width()).arg(expectedUpright.height())),
                 qPrintable(source.caps()));
        QCOMPARE(int(compositor.wholeSessions), outputTransform == WL_OUTPUT_TRANSFORM_NORMAL ? 1 : 2);
        // Even on a still desktop (holdAfterFirstFrame = true), the fresh session delivers frame 1 at once.
        Stream stream(source);
        auto picture = stream.next(3000);
        QVERIFY2(picture.has_value(), "first streaming frame did not arrive on a still desktop");
        QCOMPARE(picture->image.size(), expectedUpright);
        const int w = expectedUpright.width(), h = expectedUpright.height();
        QCOMPARE(picture->image.pixel(0, 0), QRgb(pixelAt(0, 0)));
        QCOMPARE(picture->image.pixel(w - 1, 0), QRgb(pixelAt(w - 1, 0)));
        QCOMPARE(picture->image.pixel(0, h - 1), QRgb(pixelAt(0, h - 1)));
        QCOMPARE(picture->image.pixel(w - 1, h - 1), QRgb(pixelAt(w - 1, h - 1)));
        QCOMPARE(stream.ended(), QString());
    }
    void rotatedProbeRecoversFromBufferConstraints() {
        Setup setup;
        setup.transform = WL_OUTPUT_TRANSFORM_90;
        setup.wholeBufferSize = screen;
        setup.resizedWholeSize = screen.transposed();
        setup.wholeFrameTransform = WL_OUTPUT_TRANSFORM_NORMAL;
        setup.failWholeConstraints = 1;
        setup.holdAfterFirstFrame = true;
        Compositor compositor(setup);
        QVERIFY(compositor.ready());
        ImageCopySource source;
        QSize size;
        const auto error = source.open(target(QRect(), screen.transposed()), &size, nullptr);
        QVERIFY2(!error, qPrintable(error.message));
        QCOMPARE(size, screen.transposed());
        Stream stream(source);
        auto picture = stream.next(3000);
        QVERIFY(picture);
        QCOMPARE(picture->image.size(), screen.transposed());
        QCOMPARE(picture->image.pixel(0, 0), QRgb(pixelAt(0, 0)));
        QCOMPARE(picture->image.pixel(screen.height() - 1, screen.width() - 1), QRgb(pixelAt(screen.height() - 1, screen.width() - 1)));
        QCOMPARE(stream.ended(), QString());
    }
    void aCopyThatFailsIsTriedAgain() {
        Compositor compositor({});
        ImageCopySource source;
        QVERIFY(!source.open(target(), nullptr, nullptr));
        compositor.failNext = 3;
        Stream stream(source);
        QVERIFY(stream.next());
        QCOMPARE(stream.ended(), QString());
        // One probe at open, three that failed, the picture, and the one waiting for the next.
        PUTGD_TRY_COMPARE(int(compositor.areaFrames), 6);
    }
    void copiesThatKeepFailingEndTheRecording() {
        Compositor compositor({});
        ImageCopySource source;
        QVERIFY(!source.open(target(), nullptr, nullptr));
        compositor.failNext = 100000;
        Stream stream(source);
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(stream.ended(), QString("recording_target"), 8000);
        // It waits between two tries.
        QVERIFY2(compositor.areaFrames < 40, qPrintable(QString::number(compositor.areaFrames)));
    }
    void aMonitorThatGoesAwayEndsTheRecording() {
        Compositor compositor({});
        ImageCopySource source;
        QVERIFY(!source.open(target(), nullptr, nullptr));
        Stream stream(source);
        QVERIFY(stream.next());
        PUTGD_TRY_COMPARE(int(compositor.onChange), 1);
        compositor.loseMonitor();
        PUTGD_TRY_COMPARE(stream.ended(), QString("recording_target"));
    }
    void anAreaThatGetsAnotherSizeGoesOn() {
        Compositor compositor({});
        ImageCopySource source;
        QVERIFY(!source.open(target(), nullptr, nullptr));
        Stream stream(source);
        QVERIFY(stream.next());
        PUTGD_TRY_COMPARE(int(compositor.onChange), 1);
        compositor.resize(QSize(300, 180));
        // Also on a screen where nothing else changes.
        std::optional<Stream::Picture> picture;
        do { picture = stream.next(); QVERIFY(picture); } while (picture->image.size() != QSize(300, 180));
        QCOMPARE(stream.ended(), QString());
    }
    void aRefreshBringsAPictureOfAStillScreen() {
        Compositor compositor({});
        ImageCopySource source;
        QVERIFY(!source.open(target(), nullptr, nullptr));
        Stream stream(source);
        QVERIFY(stream.next());
        PUTGD_TRY_COMPARE(int(compositor.onChange), 1);
        const auto wanted = source.refresh();
        std::optional<Stream::Picture> picture;
        do { picture = stream.next(); QVERIFY(picture); } while (picture->session != wanted);
        // One probe at open, one initial streaming copy, one refresh copy.
        QCOMPARE(int(compositor.atOnce), 3);
    }
};
QTEST_GUILESS_MAIN(RecordingAreaCopyTest)
#include "test_recording_area_copy.moc"
