// Which pictures an area recording asks a compositor for (#3505): on Hyprland the area alone, on a monitor that is neither
// scaled nor turned, and everywhere else the whole monitor. The compositor is a small one of the test's own, in a thread: a
// real one can't be told to fail a copy, or to lose its monitor at a given moment.
#include "record/ImageCopySource.h"
#include "record/SourceDescription.h"
#include "fixtures/Waits.h"
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTest>
#include <atomic>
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
const QRect area(100, 60, 200, 120);
// Every pixel of the screen says where it is.
uint32_t pixelAt(int x, int y) { return 0xff000000u | uint32_t(x) << 12 | uint32_t(y); }
void destroyed(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }
const wl_interface hyprlandOnly{"hyprland_test_v1", 1, 0, nullptr, 0, nullptr};

struct Setup {
    bool hyprland = true, screencopy = true;
    int transform = WL_OUTPUT_TRANSFORM_NORMAL;
    uint32_t format = WL_SHM_FORMAT_ARGB8888;
};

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
        if (setup_.screencopy) wl_global_create(display_, &zwlr_screencopy_manager_v1_interface, 3, this, [](wl_client* client, void* self, uint32_t version, uint32_t id) {
            static const struct zwlr_screencopy_manager_v1_interface calls = {[](wl_client*, wl_resource*, uint32_t, int32_t, wl_resource*) {}, openArea, destroyed};
            wl_resource_set_implementation(wl_resource_create(client, &zwlr_screencopy_manager_v1_interface, int(version), id), &calls, self, nullptr);
        });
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
    void draw() { later([this] { if (waits_) copied(); }); }
    void resize(QSize size) { later([this, size] { size_ = size; if (waits_) failed(); }); }
    void loseMonitor() { later([this] { if (waits_) failed(); wl_global_remove(output_); }); }

    std::atomic_int wholeSessions{0}, areaFrames{0}, atOnce{0}, onChange{0}, cursors{0}, failNext{0};

private:
    static Compositor* of(wl_resource* resource) { return static_cast<Compositor*>(wl_resource_get_user_data(resource)); }
    void later(std::function<void()> one) { std::lock_guard guard(lock_); todo_.push_back(std::move(one)); }
    static void openSession(wl_client* client, wl_resource* manager, uint32_t id, wl_resource*, uint32_t) {
        static const struct ext_image_copy_capture_session_v1_interface calls = {[](wl_client* client, wl_resource*, uint32_t id) {
            static const struct ext_image_copy_capture_frame_v1_interface calls = {destroyed, [](wl_client*, wl_resource*, wl_resource*) {},
                [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {}, [](wl_client*, wl_resource*) {}};
            wl_resource_set_implementation(wl_resource_create(client, &ext_image_copy_capture_frame_v1_interface, 1, id), &calls, nullptr, nullptr);
        }, destroyed};
        ++of(manager)->wholeSessions;
        auto* session = wl_resource_create(client, &ext_image_copy_capture_session_v1_interface, 1, id);
        wl_resource_set_implementation(session, &calls, of(manager), nullptr);
        ext_image_copy_capture_session_v1_send_buffer_size(session, uint32_t(screen.width()), uint32_t(screen.height()));
        ext_image_copy_capture_session_v1_send_shm_format(session, WL_SHM_FORMAT_XRGB8888);
        ext_image_copy_capture_session_v1_send_done(session);
    }
    static void openArea(wl_client* client, wl_resource* manager, uint32_t id, int32_t cursor, wl_resource*, int32_t x, int32_t y, int32_t width, int32_t height) {
        static const struct zwlr_screencopy_frame_v1_interface calls = {
            [](wl_client*, wl_resource* frame, wl_resource* buffer) { auto* self = of(frame); ++self->atOnce; self->buffer_ = buffer; self->copied(); },
            destroyed,
            [](wl_client*, wl_resource* frame, wl_resource* buffer) { auto* self = of(frame); ++self->onChange; self->buffer_ = buffer; self->waits_ = true; }};
        auto* self = of(manager);
        ++self->areaFrames;
        self->cursors += cursor;
        if (self->size_.isEmpty()) self->size_ = QSize(width, height);
        self->from_ = QPoint(x, y);
        self->waits_ = false;
        self->frame_ = wl_resource_create(client, &zwlr_screencopy_frame_v1_interface, wl_resource_get_version(manager), id);
        wl_resource_set_implementation(self->frame_, &calls, self, [](wl_resource* resource) { auto* self = of(resource); if (self->frame_ == resource) { self->frame_ = nullptr; self->waits_ = false; } });
        if (self->failNext > 0) { --self->failNext; self->failed(); return; }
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
        for (int y = 0; y < size_.height(); ++y) for (int x = 0; x < size_.width(); ++x) *pixels++ = pixelAt(from_.x() + x, from_.y() + y);
        wl_shm_buffer_end_access(shm);
        zwlr_screencopy_frame_v1_send_flags(frame_, 0);
        zwlr_screencopy_frame_v1_send_ready(frame_, 0, 1, 0);
    }
    void failed() { waits_ = false; zwlr_screencopy_frame_v1_send_failed(frame_); }

    const Setup setup_;
    QSize size_;
    QPoint from_;
    bool waits_ = false, ready_ = false;
    wl_display* display_ = nullptr;
    wl_global* output_ = nullptr;
    wl_resource *frame_ = nullptr, *buffer_ = nullptr;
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
        Picture picture{QImage(width, height, QImage::Format_RGB32), GST_BUFFER_OFFSET(buffer)};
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
    static ImageCopySource::Target target(QSize logical = screen) { return {false, "TEST-1", area, logical}; }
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
        QCOMPARE(size, area.size());
        Stream stream(source);
        auto picture = stream.next();
        QVERIFY(picture);
        QCOMPARE(picture->image.size(), area.size());
        QCOMPARE(picture->image.pixel(0, 0), QRgb(pixelAt(area.left(), area.top())));
        QCOMPARE(picture->image.pixel(area.width() - 1, area.height() - 1), QRgb(pixelAt(area.right(), area.bottom())));
        // The first picture is the screen as it is; the next one is copied when the screen changes.
        PUTGD_TRY_COMPARE(int(compositor.onChange), 1);
        QCOMPARE(int(compositor.atOnce), 1);
        compositor.draw();
        QVERIFY(stream.next());
        PUTGD_TRY_COMPARE(int(compositor.onChange), 2);
        QCOMPARE(int(compositor.atOnce), 1);
        // The pointer is in every picture, and nothing copied the whole monitor.
        QCOMPARE(int(compositor.cursors), int(compositor.areaFrames));
        QCOMPARE(int(compositor.wholeSessions), 0);
    }
    void everythingElseCopiesTheMonitor_data() {
        QTest::addColumn<bool>("hyprland");
        QTest::addColumn<bool>("screencopy");
        QTest::addColumn<int>("transform");
        QTest::addColumn<uint>("format");
        QTest::addColumn<QSize>("logical");
        QTest::addColumn<bool>("asked");
        QTest::newRow("another compositor") << false << true << 0 << uint(WL_SHM_FORMAT_ARGB8888) << screen << false;
        QTest::newRow("no wlr-screencopy") << true << false << 0 << uint(WL_SHM_FORMAT_ARGB8888) << screen << false;
        QTest::newRow("a scaled monitor") << true << true << 0 << uint(WL_SHM_FORMAT_ARGB8888) << QSize(512, 320) << false;
        QTest::newRow("a monitor on its side") << true << true << int(WL_OUTPUT_TRANSFORM_90) << uint(WL_SHM_FORMAT_ARGB8888) << screen.transposed() << false;
        QTest::newRow("a monitor upside down") << true << true << int(WL_OUTPUT_TRANSFORM_180) << uint(WL_SHM_FORMAT_ARGB8888) << screen << false;
        QTest::newRow("a format it can't use") << true << true << 0 << uint(WL_SHM_FORMAT_XBGR2101010) << screen << true;
    }
    void everythingElseCopiesTheMonitor() {
        QFETCH(bool, hyprland);
        QFETCH(bool, screencopy);
        QFETCH(int, transform);
        QFETCH(uint, format);
        QFETCH(QSize, logical);
        QFETCH(bool, asked);
        Compositor compositor({hyprland, screencopy, transform, format});
        QVERIFY(compositor.ready());
        ImageCopySource source;
        QSize size;
        const auto error = source.open(target(logical), &size, nullptr);
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY(!source.copiesArea());
        QCOMPARE(size, transform % 2 ? screen.transposed() : screen);
        QCOMPARE(int(compositor.wholeSessions), 1);
        QCOMPARE(int(compositor.areaFrames), asked ? 1 : 0);
    }
    void aCopyThatFailsIsTriedAgain() {
        Compositor compositor({});
        ImageCopySource source;
        QVERIFY(!source.open(target(), nullptr, nullptr));
        compositor.failNext = 3;
        Stream stream(source);
        QVERIFY(stream.next());
        QCOMPARE(stream.ended(), QString());
        // One to learn the size, the three that failed, the picture, and the one that waits for the next.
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
        QCOMPARE(int(compositor.atOnce), 2);
    }
};
QTEST_GUILESS_MAIN(RecordingAreaCopyTest)
#include "test_recording_area_copy.moc"
