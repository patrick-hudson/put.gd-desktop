#include "record/FrameTap.h"
#include <QTest>
#include <gst/base/gstpushsrc.h>
#include <vector>
using putgd::record::FrameTap;

// A stand-in for PipeWire's source: sends the listed 16 x 16 frames, then nothing more.
namespace {
struct Sent { uint8_t grey; bool empty; };  // empty: marked as KWin marks a buffer without a picture
std::vector<Sent> script;
struct FakeSource { GstPushSrc parent; size_t next; };
struct FakeSourceClass { GstPushSrcClass parent; };
G_DEFINE_TYPE(FakeSource, fake_source, GST_TYPE_PUSH_SRC)
GstFlowReturn create(GstPushSrc* base, GstBuffer** out) {
    auto* self = reinterpret_cast<FakeSource*>(base);
    if (self->next == script.size()) return GST_FLOW_EOS;
    const Sent sent = script[self->next++];
    *out = gst_buffer_new_allocate(nullptr, 16 * 16 * 4, nullptr);
    gst_buffer_memset(*out, 0, sent.grey, 16 * 16 * 4);
    if (sent.empty) GST_BUFFER_FLAG_SET(*out, GST_BUFFER_FLAG_CORRUPTED);
    return GST_FLOW_OK;
}
void fake_source_init(FakeSource*) {}
void fake_source_class_init(FakeSourceClass* type) {
    // The properties put.gd sets on the real one; only their names matter here.
    auto* object = G_OBJECT_CLASS(type);
    object->set_property = [](GObject*, guint, const GValue*, GParamSpec*) {};
    guint id = 0;
    g_object_class_install_property(object, ++id, g_param_spec_string("path", "", "", nullptr, G_PARAM_WRITABLE));
    for (const char* name : {"min-buffers", "keepalive-time"}) g_object_class_install_property(object, ++id, g_param_spec_int(name, "", "", 0, G_MAXINT, 0, G_PARAM_WRITABLE));
    g_object_class_install_property(object, ++id, g_param_spec_boolean("resend-last", "", "", false, G_PARAM_WRITABLE));
    static GstStaticPadTemplate pad = GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw,format=BGRx,width=16,height=16,framerate=0/1"));
    gst_element_class_add_static_pad_template(GST_ELEMENT_CLASS(type), &pad);
    gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(type), "Test source", "Source", "Listed frames", "put.gd");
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
};
QTEST_GUILESS_MAIN(FrameTapTest)
#include "test_frame_tap.moc"
