#include "record/FrameTap.h"
#include "record/KdeRegionPlan.h"
#include <QScopeGuard>
#include <QTest>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <gst/base/gstpushsrc.h>
#include <mutex>
#include <vector>
using putgd::record::FrameTap;
using putgd::record::KdeRegionPlan;
using putgd::record::planKdeRegion;

// A stand-in for PipeWire's source: sends the listed frames, then nothing more.
namespace {
struct Sent { uint8_t grey; bool empty; GstClockTime pts = GST_CLOCK_TIME_NONE; };  // empty: marked as KWin marks a buffer without a picture
std::vector<Sent> script;
int frameW = 16, frameH = 16;
std::vector<uint8_t> framePixels;  // non-empty: send exact BGRx buffer of size frameW * frameH * 4
bool liveSource = false;
std::mutex gateMutex;
std::condition_variable gateCv;
size_t gateLimit = SIZE_MAX;
bool gateAbort = false;
struct FakeSource { GstPushSrc parent; size_t next; };
struct FakeSourceClass { GstPushSrcClass parent; };
G_DEFINE_TYPE(FakeSource, fake_source, GST_TYPE_PUSH_SRC)
gboolean startSource(GstBaseSrc* base) {
    reinterpret_cast<FakeSource*>(base)->next = 0;
    { std::lock_guard lock(gateMutex); gateAbort = false; }
    return TRUE;
}
gboolean unlockSource(GstBaseSrc*) {
    { std::lock_guard lock(gateMutex); gateAbort = true; }
    gateCv.notify_all();
    return TRUE;
}
gboolean unlockStopSource(GstBaseSrc*) {
    { std::lock_guard lock(gateMutex); gateAbort = false; }
    return TRUE;
}
// Mirrors gst_pipewire_src_get_times(): for a live source, sync on buffer PTS.
void getTimes(GstBaseSrc* base, GstBuffer* buffer, GstClockTime* start, GstClockTime* end) {
    *start = *end = GST_CLOCK_TIME_NONE;
    if (gst_base_src_is_live(base) && GST_BUFFER_PTS_IS_VALID(buffer)) {
        *start = GST_BUFFER_PTS(buffer);
        if (GST_BUFFER_DURATION_IS_VALID(buffer)) *end = *start + GST_BUFFER_DURATION(buffer);
    }
}
GstCaps* getCaps(GstBaseSrc*, GstCaps* filter) {
    GstCaps* caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "BGRx",
                                        "width", G_TYPE_INT, frameW, "height", G_TYPE_INT, frameH,
                                        "framerate", GST_TYPE_FRACTION, 0, 1, nullptr);
    if (!filter) return caps;
    GstCaps* result = gst_caps_intersect_full(filter, caps, GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref(caps);
    return result;
}
GstFlowReturn create(GstPushSrc* base, GstBuffer** out) {
    auto* self = reinterpret_cast<FakeSource*>(base);
    {
        std::unique_lock lock(gateMutex);
        gateCv.wait(lock, [&] { return gateAbort || self->next < gateLimit; });
        if (gateAbort) return GST_FLOW_FLUSHING;
    }
    if (self->next == script.size()) return GST_FLOW_EOS;
    const Sent sent = script[self->next++];
    const size_t bytes = size_t(frameW) * size_t(frameH) * 4;
    *out = gst_buffer_new_allocate(nullptr, bytes, nullptr);
    if (!framePixels.empty() && framePixels.size() == bytes) {
        GstMapInfo map{};
        if (gst_buffer_map(*out, &map, GST_MAP_WRITE)) {
            std::memcpy(map.data, framePixels.data(), bytes);
            gst_buffer_unmap(*out, &map);
        }
    } else {
        gst_buffer_memset(*out, 0, sent.grey, bytes);
    }
    if (GST_CLOCK_TIME_IS_VALID(sent.pts)) {
        GST_BUFFER_PTS(*out) = sent.pts;
        GST_BUFFER_DTS(*out) = sent.pts;
    }
    if (sent.empty) GST_BUFFER_FLAG_SET(*out, GST_BUFFER_FLAG_CORRUPTED);
    return GST_FLOW_OK;
}
void fake_source_init(FakeSource* self) {
    gst_base_src_set_format(GST_BASE_SRC(self), GST_FORMAT_TIME);
    gst_base_src_set_live(GST_BASE_SRC(self), liveSource);
}
void fake_source_class_init(FakeSourceClass* type) {
    // The properties put.gd sets on the real one; only their names matter here.
    auto* object = G_OBJECT_CLASS(type);
    object->set_property = [](GObject*, guint, const GValue*, GParamSpec*) {};
    guint id = 0;
    g_object_class_install_property(object, ++id, g_param_spec_string("path", "", "", nullptr, G_PARAM_WRITABLE));
    for (const char* name : {"min-buffers", "keepalive-time"}) g_object_class_install_property(object, ++id, g_param_spec_int(name, "", "", 0, G_MAXINT, 0, G_PARAM_WRITABLE));
    g_object_class_install_property(object, ++id, g_param_spec_boolean("resend-last", "", "", false, G_PARAM_WRITABLE));
    static GstStaticPadTemplate pad = GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw,format=BGRx,width=[1,4096],height=[1,4096],framerate=0/1"));
    gst_element_class_add_static_pad_template(GST_ELEMENT_CLASS(type), &pad);
    gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(type), "Test source", "Source", "Listed frames", "put.gd");
    auto* base = GST_BASE_SRC_CLASS(type);
    base->start = startSource;
    base->unlock = unlockSource;
    base->unlock_stop = unlockStopSource;
    base->get_times = getTimes;
    base->get_caps = getCaps;
    type->parent.create = create;
}
}

class FrameTapTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        gst_init(nullptr, nullptr);
        QVERIFY(gst_element_register(nullptr, "pipewiresrc", GST_RANK_NONE, fake_source_get_type()));
    }
    // #2922: KWin sends buffers without a picture between good ones. They are black or hold an older
    // frame, and one that a scrolling capture started from made it lose the page at once.
    void aBufferMarkedAsEmptyIsNeverAFrame_data() {
        QTest::addColumn<std::vector<Sent>>("sent");
        QTest::addColumn<int>("newest");  // -1: no frame at all
        QTest::newRow("empty after the page") << std::vector<Sent>{{200, false}, {0, true}} << 200;
        QTest::newRow("an older frame again") << std::vector<Sent>{{90, false}, {200, false}, {90, true}} << 200;
        QTest::newRow("empty first") << std::vector<Sent>{{0, true}, {200, false}} << 200;
        QTest::newRow("nothing but empty") << std::vector<Sent>{{0, true}, {0, true}} << -1;
        QTest::newRow("a page that is black") << std::vector<Sent>{{200, false}, {0, false}} << 0;
    }
    void aBufferMarkedAsEmptyIsNeverAFrame() {
        QFETCH(std::vector<Sent>, sent);
        QFETCH(int, newest);
        frameW = 16;
        frameH = 16;
        framePixels.clear();
        script = sent;
        FrameTap tap;
        FrameTap::Source source;
        source.pipewireNode = 1;
        const auto error = tap.start(source);
        QVERIFY2(!error, qPrintable(error.message));
        // The stream ends after its last frame, so the newest frame is known.
        int last = -1;
        while (!tap.lost()) if (const auto frame = tap.nextFrame(1000)) last = frame->view.data[0];
        QCOMPARE(last, newest);
    }
    // #2721: an aligned KWin region stream is cropped strictly to the selected
    // region's pixels; nothing from the padded border leaks into the frames,
    // including after freshFrame() restarts the PipeWire link.
    void alignedRegionCropExcludesBorderPixels() {
        const KdeRegionPlan plan = planKdeRegion(QRect(268, 138, 886, 514), QRect(0, 0, 1536, 864), 1.25, QSize(1920, 1080));
        QCOMPARE(plan.streamSize, QSize(1110, 645));
        QCOMPARE(plan.crop, QRect(0, 3, 1108, 642));

        // Build a stream frame with 0xFE sentinel pixels everywhere outside `plan.crop`
        // and distinct non-sentinel (B, G, R) values inside `plan.crop`.
        frameW = plan.streamSize.width();
        frameH = plan.streamSize.height();
        framePixels.assign(size_t(frameW) * size_t(frameH) * 4, 0xFE);
        for (int y = 0; y < plan.crop.height(); ++y) {
            for (int x = 0; x < plan.crop.width(); ++x) {
                const size_t i = (size_t(plan.crop.y() + y) * size_t(frameW) + size_t(plan.crop.x() + x)) * 4;
                framePixels[i + 0] = uint8_t((x * 7 + y) % 250);
                framePixels[i + 1] = uint8_t((y * 11 + x) % 250);
                framePixels[i + 2] = uint8_t(((x ^ y) + 17) % 250);
                framePixels[i + 3] = 0xFF;
            }
        }
        script = {{0, false}};
        FrameTap::Source source;
        source.pipewireNode = 1;
        source.streamSize = plan.streamSize;
        source.crop = plan.crop;
        QVERIFY(FrameTap::describe(source).contains(QStringLiteral("videocrop left=0 top=3 right=2 bottom=0")));

        FrameTap tap;
        const auto error = tap.start(source);
        QVERIFY2(!error, qPrintable(error.message));
        const auto verifyFrame = [&](const std::optional<putgd::record::RunFrame>& f) {
            QVERIFY(f.has_value());
            QCOMPARE(f->view.width, plan.crop.width());
            QCOMPARE(f->view.height, plan.crop.height());
            for (int y = 0; y < f->view.height; ++y) {
                const uint8_t* row = f->view.row(y);
                for (int x = 0; x < f->view.width; ++x) {
                    const uint8_t* p = row + size_t(x) * 4;
                    QVERIFY2(p[0] != 0xFE || p[1] != 0xFE || p[2] != 0xFE, "border sentinel pixel leaked into cropped frame");
                    QCOMPARE(p[0], uint8_t((x * 7 + y) % 250));
                    QCOMPARE(p[1], uint8_t((y * 11 + x) % 250));
                    QCOMPARE(p[2], uint8_t(((x ^ y) + 17) % 250));
                }
            }
        };
        verifyFrame(tap.nextFrame(2000));
        verifyFrame(tap.freshFrame(2000));
        framePixels.clear();
    }
    // S2: if the compositor delivers a frame whose size disagrees with the
    // planned streamSize, videocrop's output dimensions won't match crop.size().
    // FrameTap must refuse to deliver shifted/border-leaking pixels and mark the tap lost.
    void mismatchedStreamSizeMarksTapLost() {
        const KdeRegionPlan plan = planKdeRegion(QRect(268, 138, 886, 514), QRect(0, 0, 1536, 864), 1.25, QSize(1920, 1080));
        frameW = plan.streamSize.width() + 2;
        frameH = plan.streamSize.height();
        framePixels.clear();
        script = {{180, false}};
        FrameTap::Source source;
        source.pipewireNode = 1;
        source.streamSize = plan.streamSize;
        source.crop = plan.crop;
        FrameTap tap;
        const auto error = tap.start(source);
        QVERIFY2(!error, qPrintable(error.message));
        const auto frame = tap.nextFrame(2000);
        QVERIFY(!frame.has_value());
        QVERIFY(tap.lost());
    }
    // #3655: KWin 6.3.6 stamps a region stream's initial frame with the output's
    // last presentation timestamp, which can sit seconds in the past on an idle
    // screen. Plain live pipewiresrc anchors GstBaseSrc's clock sync to that
    // stale first PTS and sleeps the streaming thread whenever fresh frames
    // arrive ahead of it. FrameTap must use the no-sync subclass so a jump from
    // a stale first-frame PTS never blocks later frames.
    void staleFirstFramePtsDoesNotBlockLaterFrames() {
        frameW = 16;
        frameH = 16;
        framePixels.clear();
        liveSource = true;
        { std::lock_guard lock(gateMutex); gateLimit = 1; gateAbort = false; }
        const auto restore = qScopeGuard([] {
            liveSource = false;
            { std::lock_guard lock(gateMutex); gateLimit = SIZE_MAX; gateAbort = false; }
            gateCv.notify_all();
        });
        // Frame 2 jumps 60 s ahead of frame 1's stale PTS: plain live GstBaseSrc
        // sync sleeps for 60 s before pushing it; putgdpipewiresrc pushes at once.
        script = {
            {50, false, 100 * GST_SECOND},
            {120, false, 160 * GST_SECOND},
            {200, false, 160 * GST_SECOND + 16 * GST_MSECOND},
        };
        FrameTap::Source source;
        source.pipewireNode = 1;
        FrameTap tap;
        const auto error = tap.start(source);
        QVERIFY2(!error, qPrintable(error.message));
        const auto first = tap.nextFrame(2000);
        QVERIFY(first.has_value());
        QCOMPARE(first->view.data[0], uint8_t(50));
        { std::lock_guard lock(gateMutex); gateLimit = 2; }
        gateCv.notify_all();
        const auto second = tap.nextFrame(2000);
        QVERIFY2(second.has_value(), "stale first-frame PTS stalled the next frame on GstBaseSrc clock sync");
        QCOMPARE(second->view.data[0], uint8_t(120));
        { std::lock_guard lock(gateMutex); gateLimit = 3; }
        gateCv.notify_all();
        const auto third = tap.nextFrame(2000);
        QVERIFY(third.has_value());
        QCOMPARE(third->view.data[0], uint8_t(200));
        QVERIFY(FrameTap::describe(source).startsWith(QStringLiteral("putgdpipewiresrc ")));
    }
};
QTEST_GUILESS_MAIN(FrameTapTest)
#include "test_frame_tap.moc"
