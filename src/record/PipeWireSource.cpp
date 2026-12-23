#include "PipeWireSource.h"
#include <gst/base/gstbasesrc.h>
#include <mutex>

namespace putgd::record {
namespace {
void noSyncTimes(GstBaseSrc*, GstBuffer*, GstClockTime* start, GstClockTime* end) {
    *start = *end = GST_CLOCK_TIME_NONE;
}
void noSyncPipeWireSourceClassInit(gpointer klass, gpointer) {
    GST_BASE_SRC_CLASS(klass)->get_times = noSyncTimes;
}
}

QString noSyncPipeWireSource() {
    static std::mutex mutex;
    static QString registered;
    std::lock_guard lock(mutex);
    if (!registered.isEmpty()) return registered;
    if (!gst_is_initialized()) return {};
    GstElementFactory* factory = gst_element_factory_find("pipewiresrc");
    if (!factory) return {};
    GstPluginFeature* loaded = gst_plugin_feature_load(GST_PLUGIN_FEATURE(factory));
    gst_object_unref(factory);
    if (!loaded) return {};
    const GType parent = gst_element_factory_get_element_type(GST_ELEMENT_FACTORY(loaded));
    gst_object_unref(loaded);
    GTypeQuery query{};
    g_type_query(parent, &query);
    if (!query.type || !g_type_is_a(parent, GST_TYPE_BASE_SRC)) return {};
    const GTypeInfo info{guint16(query.class_size), nullptr, nullptr, noSyncPipeWireSourceClassInit, nullptr, nullptr, guint16(query.instance_size), 0, nullptr, nullptr};
    GType type = g_type_from_name("PutgdPipeWireSrc");
    if (!type) type = g_type_register_static(parent, "PutgdPipeWireSrc", &info, GTypeFlags(0));
    if (!type || !gst_element_register(nullptr, "putgdpipewiresrc", GST_RANK_NONE, type)) return {};
    registered = QStringLiteral("putgdpipewiresrc");
    return registered;
}
}
