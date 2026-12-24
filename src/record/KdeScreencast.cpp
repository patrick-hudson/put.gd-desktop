#include "KdeScreencast.h"
#include "DebugLog.h"
#include "KdeRegionPlan.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QSocketNotifier>
#include <QTimer>
#include <wayland-client.h>
#include "xdg-output-unstable-v1-client-protocol.h"
#include "zkde-screencast-unstable-v1-client-protocol.h"
#include "putgd/strings/record.h"

namespace putgd::record {
struct KdeScreencast::Impl {
    // mode: the current mode's size in the output's own pixels, as wl_output reports it (before its transform).
    struct Output { Impl* owner = nullptr; wl_output* native = nullptr; zxdg_output_v1* xdg = nullptr; uint32_t id = 0; QString name; QRect logical; QSize mode; int32_t transform = 0; };
    static uint32_t pointerMode(bool hidden) { return hidden ? ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_HIDDEN : ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_EMBEDDED; }
    KdeScreencast& q;
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    zxdg_output_manager_v1* manager = nullptr;
    zkde_screencast_unstable_v1* screencast = nullptr;
    uint32_t screencastVersion = 0;
    zkde_screencast_stream_unstable_v1* stream = nullptr;
    QList<Output*> outputs;
    QSocketNotifier* notifier = nullptr;
    Done done;
    Stream pending;
    bool lostSignalled = false;
    // Set when streamOutput() opens a full-monitor `stream_region` instead of
    // `stream_output` (#3745): watch the backing wl_output/xdg_output so
    // removal or geometry/mode/transform change closes the stream cleanly
    // rather than silently recording mismatched or black pixels.
    bool watchingOutput = false;
    uint32_t watchedOutputId = 0;
    QRect watchedLogical;
    QSize watchedMode;
    int32_t watchedTransform = 0;
    double watchedScale = 1.0;
    void watchOutputLost(const QString& detail) {
        if (!watchingOutput || !stream) return;
        watchingOutput = false;
        watchedOutputId = 0;
        debugLog("kde screencast: " + detail);
        if (auto cb = std::exchange(done, {})) {
            zkde_screencast_stream_unstable_v1_close(stream);
            stream = nullptr;
            if (display) wl_display_flush(display);
            cb({"recording_source_lost", putgd::strings::record::kde_screencast::kwin_closed_the_screen_cast(), {}}, {});
            return;
        }
        // Leave the Wayland stream alive until RecordSession::releaseAcquisition()
        // finishes draining EOS so pipewiresrc does not fail the drain.
        if (!lostSignalled) {
            lostSignalled = true;
            QMetaObject::invokeMethod(&q, [owner = QPointer<KdeScreencast>(&q)] { if (owner) emit owner->lost(); }, Qt::QueuedConnection);
        }
    }
    void checkWatchedOutput(const Output* output) {
        if (!watchingOutput || !stream || !output) return;
        if (output->id == watchedOutputId) {
            if (output->logical == watchedLogical && output->mode == watchedMode && output->transform == watchedTransform) return;
            watchOutputLost(QStringLiteral("watched output %1 changed (logical %2,%3 %4x%5 mode %6x%7 transform %8)")
                                .arg(output->name)
                                .arg(output->logical.x()).arg(output->logical.y())
                                .arg(output->logical.width()).arg(output->logical.height())
                                .arg(output->mode.width()).arg(output->mode.height())
                                .arg(output->transform));
            return;
        }
        if (screencastVersion >= 5 && !output->mode.isEmpty() && output->logical.isValid() &&
            output->logical.intersects(watchedLogical) && outputScale(*output) > watchedScale + 1e-6) {
            watchOutputLost(QStringLiteral("higher-scale output %1 now overlaps watched region").arg(output->name));
        }
    }
    static bool isTurned(const Output& output) {
        return output.transform == WL_OUTPUT_TRANSFORM_90 || output.transform == WL_OUTPUT_TRANSFORM_270 ||
               output.transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 || output.transform == WL_OUTPUT_TRANSFORM_FLIPPED_270;
    }
    static double outputScale(const Output& output) {
        return inferKdeOutputScale(output.mode, output.logical.size(), isTurned(output));
    }
    explicit Impl(KdeScreencast& owner) : q(owner) {}
    static void logical_position(void* data, zxdg_output_v1*, int32_t x, int32_t y) { auto* o = static_cast<Output*>(data); o->logical.moveTopLeft({x, y}); }
    static void logical_size(void* data, zxdg_output_v1*, int32_t w, int32_t h) { auto* o = static_cast<Output*>(data); o->logical.setSize({w, h}); }
    static void xdg_done(void* data, zxdg_output_v1*) { auto* o = static_cast<Output*>(data); if (o->owner) o->owner->checkWatchedOutput(o); }
    static void xdg_name(void* data, zxdg_output_v1*, const char* name) { static_cast<Output*>(data)->name = QString::fromUtf8(name); }
    static void xdg_description(void*, zxdg_output_v1*, const char*) {}
    static void wl_geometry(void* data, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t transform) { static_cast<Output*>(data)->transform = transform; }
    static void wl_mode(void* data, wl_output*, uint32_t flags, int32_t width, int32_t height, int32_t) { if (flags & WL_OUTPUT_MODE_CURRENT) static_cast<Output*>(data)->mode = QSize(width, height); }
    static void wl_done(void* data, wl_output*) { auto* o = static_cast<Output*>(data); if (o->owner) o->owner->checkWatchedOutput(o); }
    static void wl_scale(void*, wl_output*, int32_t) {}
    static void wl_name(void* data, wl_output*, const char* name) { auto* o = static_cast<Output*>(data); if (o->name.isEmpty()) o->name = QString::fromUtf8(name); }
    static void wl_description(void*, wl_output*, const char*) {}
    void bindXdg(Output* output) {
        if (!manager || output->xdg) return;
        output->xdg = zxdg_output_manager_v1_get_xdg_output(manager, output->native);
        static const zxdg_output_v1_listener listener{logical_position, logical_size, xdg_done, xdg_name, xdg_description};
        zxdg_output_v1_add_listener(output->xdg, &listener, output);
    }
    static void global(void* data, wl_registry* registry, uint32_t id, const char* interface, uint32_t version) {
        auto* self = static_cast<Impl*>(data);
        const QString name = QString::fromUtf8(interface);
        if (name == "zxdg_output_manager_v1") {
            self->manager = static_cast<zxdg_output_manager_v1*>(wl_registry_bind(registry, id, &zxdg_output_manager_v1_interface, std::min(version, 3u)));
            for (auto* output : self->outputs) self->bindXdg(output);
        } else if (name == "wl_output") {
            auto* output = new Output;
            output->owner = self;
            output->id = id;
            output->native = static_cast<wl_output*>(wl_registry_bind(registry, id, &wl_output_interface, std::min(version, 4u)));
            static const wl_output_listener listener{wl_geometry, wl_mode, wl_done, wl_scale, wl_name, wl_description};
            wl_output_add_listener(output->native, &listener, output);
            self->outputs.append(output);
            self->bindXdg(output);
        } else if (name == "zkde_screencast_unstable_v1") {
            self->screencastVersion = std::min(version, 5u);
            self->screencast = static_cast<zkde_screencast_unstable_v1*>(wl_registry_bind(registry, id, &zkde_screencast_unstable_v1_interface, self->screencastVersion));
        }
    }
    static void removed(void* data, wl_registry*, uint32_t id) {
        auto* self = static_cast<Impl*>(data);
        for (int i = 0; i < self->outputs.size(); ++i) {
            Output* output = self->outputs[i];
            if (output->id != id) continue;
            const QString name = output->name;
            self->outputs.removeAt(i);
            if (output->xdg) zxdg_output_v1_destroy(output->xdg);
            if (output->native) wl_output_destroy(output->native);
            delete output;
            if (self->watchingOutput && self->watchedOutputId == id)
                self->watchOutputLost(QStringLiteral("watched output %1 removed").arg(name.isEmpty() ? QString::number(id) : name));
            break;
        }
    }
    static void created(void* data, zkde_screencast_stream_unstable_v1*, uint32_t node) {
        auto* self = static_cast<Impl*>(data);
        self->pending.node = node;
        debugLog(QStringLiteral("kde screencast: stream node %1 for %2").arg(node).arg(self->pending.output.isEmpty() ? QStringLiteral("region") : self->pending.output));
        self->lostSignalled = false;
        if (auto done = std::exchange(self->done, {})) done({}, self->pending);
    }
    static void failed(void* data, zkde_screencast_stream_unstable_v1*, const char* error) {
        auto* self = static_cast<Impl*>(data);
        self->watchingOutput = false;
        self->watchedOutputId = 0;
        debugLog(QStringLiteral("kde screencast: failed: %1").arg(QString::fromUtf8(error)));
        if (auto done = std::exchange(self->done, {})) done({"recording_source_failed", putgd::strings::record::kde_screencast::kwin_refused_the_screen_cast(QString::fromUtf8(error)), {}}, {});
    }
    static void closed(void* data, zkde_screencast_stream_unstable_v1*) {
        auto* self = static_cast<Impl*>(data);
        self->watchingOutput = false;
        self->watchedOutputId = 0;
        debugLog("kde screencast: stream closed by the compositor");
        if (auto done = std::exchange(self->done, {})) { done({"recording_source_lost", putgd::strings::record::kde_screencast::kwin_closed_the_screen_cast(), {}}, {}); return; }
        // The stream was running: tell the session once (a streamed window closed).
        if (self->stream && !self->lostSignalled) { self->lostSignalled = true; QMetaObject::invokeMethod(&self->q, [owner = QPointer<KdeScreencast>(&self->q)] { if (owner) emit owner->lost(); }, Qt::QueuedConnection); }
    }
    bool connect() {
        if (display) return true;
        display = wl_display_connect(nullptr);
        if (!display) return false;
        registry = wl_display_get_registry(display);
        static const wl_registry_listener listener{global, removed};
        wl_registry_add_listener(registry, &listener, this);
        wl_display_roundtrip(display);  // globals
        wl_display_roundtrip(display);  // output names and logical geometry
        notifier = new QSocketNotifier(wl_display_get_fd(display), QSocketNotifier::Read, &q);
        QObject::connect(notifier, &QSocketNotifier::activated, &q, [this] { if (wl_display_prepare_read(display) == 0) wl_display_read_events(display); wl_display_dispatch_pending(display); wl_display_flush(display); });
        return true;
    }
    void listen(zkde_screencast_stream_unstable_v1* s) {
        static const zkde_screencast_stream_unstable_v1_listener listener{closed, created, failed};
        zkde_screencast_stream_unstable_v1_add_listener(s, &listener, this);
        wl_display_flush(display);
    }
    ~Impl() {
        if (stream) zkde_screencast_stream_unstable_v1_close(stream);
        for (auto* output : outputs) { if (output->xdg) zxdg_output_v1_destroy(output->xdg); if (output->native) wl_output_destroy(output->native); delete output; }
        if (screencast) zkde_screencast_unstable_v1_destroy(screencast);
        if (manager) zxdg_output_manager_v1_destroy(manager);
        if (registry) wl_registry_destroy(registry);
        if (display) { wl_display_flush(display); wl_display_disconnect(display); }
    }
};

KdeScreencast::KdeScreencast(QObject* parent) : QObject(parent), d_(std::make_unique<Impl>(*this)) {}
KdeScreencast::~KdeScreencast() = default;

bool KdeScreencast::available(QJsonObject& facts, QString* reason) {
    if (!d_->connect()) { if (reason) *reason = "wayland_unavailable"; return false; }
    QJsonArray outputs;
    for (const auto* output : d_->outputs) outputs.append(QJsonObject{{"name", output->name}, {"logical", QJsonArray{output->logical.x(), output->logical.y(), output->logical.width(), output->logical.height()}}});
    facts["outputs"] = outputs;
    if (!d_->screencast) { if (reason) *reason = "kde_screencast_unavailable"; return false; }
    facts["version"] = int(d_->screencastVersion);
    if (d_->screencastVersion < 3) { if (reason) *reason = "kde_screencast_too_old"; return false; }
    return true;
}

void KdeScreencast::streamOutput(const QString& name, Done done, bool pointerHidden) {
    QJsonObject facts;
    QString reason;
    if (!available(facts, &reason)) { done({"recording_unsupported", putgd::strings::record::kde_screencast::kwin_screen_casting_is_unavailable_reason(reason), {}}, {}); return; }
    if (d_->done || d_->stream) { done({"recording_state", putgd::strings::record::kde_screencast::a_kwin_screen_cast_is(), {}}, {}); return; }
    int chosenIndex = -1;
    for (int i = 0; i < d_->outputs.size(); ++i) if (name.isEmpty() || d_->outputs[i]->name == name) { chosenIndex = i; break; }
    if (chosenIndex < 0) { done({"recording_target", putgd::strings::record::failure::monitor_missing(), {{"identity", name}}}, {}); return; }
    const Impl::Output* chosen = d_->outputs[chosenIndex];
    const bool kwinChooses = d_->screencastVersion >= 5;
    std::vector<KdeOutputInfo> infos;
    infos.reserve(size_t(d_->outputs.size()));
    for (const auto* o : std::as_const(d_->outputs)) {
        const QSize phys = kdeOutputPhysicalSize(o->mode, Impl::isTurned(*o));
        const double inferred = Impl::outputScale(*o);
        const double effective = kwinChooses ? inferred : wl_fixed_to_double(wl_fixed_from_double(inferred));
        infos.push_back({o->logical, phys, effective});
    }
    const KdeOutputStreamPlan plan = planKdeOutputStream(chosenIndex, infos, kwinChooses);
    d_->watchingOutput = false;
    d_->watchedOutputId = 0;
    d_->pending = {0, chosen->logical, chosen->name, plan.streamSize, {}, 0.0, !plan.useRegion};
    d_->done = std::move(done);
    if (plan.useRegion) {
        const double sendScale = kwinChooses ? 0.0 : Impl::outputScale(*chosen);
        d_->watchingOutput = true;
        d_->watchedOutputId = chosen->id;
        d_->watchedLogical = chosen->logical;
        d_->watchedMode = chosen->mode;
        d_->watchedTransform = chosen->transform;
        d_->watchedScale = plan.scale;
        debugLog(QStringLiteral("kde screencast: output %1 via region %2,%3 %4x%5 (%6x%7) scale %8 (asked %9), pointer %10")
                     .arg(chosen->name)
                     .arg(chosen->logical.x()).arg(chosen->logical.y())
                     .arg(chosen->logical.width()).arg(chosen->logical.height())
                     .arg(plan.streamSize.width()).arg(plan.streamSize.height())
                     .arg(plan.scale, 0, 'f', 4).arg(sendScale)
                     .arg(pointerHidden ? "hidden" : "embedded"));
        d_->stream = zkde_screencast_unstable_v1_stream_region(
            d_->screencast, chosen->logical.x(), chosen->logical.y(),
            uint32_t(chosen->logical.width()), uint32_t(chosen->logical.height()),
            wl_fixed_from_double(sendScale), Impl::pointerMode(pointerHidden));
        d_->listen(d_->stream);
        return;
    }
    if (plan.streamSize.isValid()) {
        debugLog(QStringLiteral("kde screencast: output %1 fallback stream_output logical %2,%3 %4x%5 physical %6x%7, pointer %8")
                     .arg(chosen->name)
                     .arg(chosen->logical.x()).arg(chosen->logical.y())
                     .arg(chosen->logical.width()).arg(chosen->logical.height())
                     .arg(plan.streamSize.width()).arg(plan.streamSize.height())
                     .arg(pointerHidden ? "hidden" : "embedded"));
    }
    d_->stream = zkde_screencast_unstable_v1_stream_output(d_->screencast, chosen->native, Impl::pointerMode(pointerHidden));
    d_->listen(d_->stream);
}

void KdeScreencast::streamRegion(const QRect& logical, Done done, bool pointerHidden, bool outputScale) {
    QJsonObject facts;
    QString reason;
    if (!available(facts, &reason)) { done({"recording_unsupported", putgd::strings::record::kde_screencast::kwin_screen_casting_is_unavailable_reason(reason), {}}, {}); return; }
    if (d_->done || d_->stream) { done({"recording_state", putgd::strings::record::kde_screencast::a_kwin_screen_cast_is(), {}}, {}); return; }
    d_->watchingOutput = false;
    d_->watchedOutputId = 0;
    d_->pending = {0, logical, {}, {}, {}};
    d_->done = std::move(done);
    if (outputScale) {
        const bool kwinChooses = d_->screencastVersion >= 5;
        std::vector<KdeOutputInfo> infos;
        infos.reserve(size_t(d_->outputs.size()));
        for (const auto* o : std::as_const(d_->outputs)) {
            const QSize phys = kdeOutputPhysicalSize(o->mode, Impl::isTurned(*o));
            const double inferred = Impl::outputScale(*o);
            const double effective = kwinChooses ? inferred : wl_fixed_to_double(wl_fixed_from_double(inferred));
            infos.push_back({o->logical, phys, effective});
        }
        if (const auto selected = planKdeRegionForOutputs(logical, infos, kwinChooses)) {
            const Impl::Output* chosen = d_->outputs[selected->outputIndex];
            const KdeRegionPlan& plan = selected->plan;
            const double sendScale = kwinChooses ? 0.0 : Impl::outputScale(*chosen);
            d_->pending.streamSize = plan.streamSize;
            d_->pending.crop = plan.crop;
            const QString cropText = plan.crop.isValid()
                ? QStringLiteral("%1,%2 %3x%4").arg(plan.crop.x()).arg(plan.crop.y()).arg(plan.crop.width()).arg(plan.crop.height())
                : QStringLiteral("none");
            if (plan.useOutput) {
                d_->pending.output = chosen->name;
                d_->pending.usesOutputStream = true;
                debugLog(QStringLiteral("kde screencast: region %1,%2 %3x%4 via output (%5x%6) crop %7 scale %8, pointer %9")
                             .arg(logical.x()).arg(logical.y()).arg(logical.width()).arg(logical.height())
                             .arg(plan.streamSize.width()).arg(plan.streamSize.height()).arg(cropText)
                             .arg(selected->scale, 0, 'f', 4).arg(pointerHidden ? "hidden" : "embedded"));
                d_->stream = zkde_screencast_unstable_v1_stream_output(d_->screencast, chosen->native, Impl::pointerMode(pointerHidden));
                d_->listen(d_->stream);
                return;
            }
            debugLog(QStringLiteral("kde screencast: region %1,%2 %3x%4 aligned %5,%6 %7x%8 (%9x%10) crop %11 scale %12 (asked %13), pointer %14")
                         .arg(logical.x()).arg(logical.y()).arg(logical.width()).arg(logical.height())
                         .arg(plan.streamLogical.x()).arg(plan.streamLogical.y()).arg(plan.streamLogical.width()).arg(plan.streamLogical.height())
                         .arg(plan.streamSize.width()).arg(plan.streamSize.height()).arg(cropText)
                         .arg(selected->scale, 0, 'f', 4).arg(sendScale).arg(pointerHidden ? "hidden" : "embedded"));
            d_->stream = zkde_screencast_unstable_v1_stream_region(d_->screencast, plan.streamLogical.x(), plan.streamLogical.y(),
                                                                   uint32_t(plan.streamLogical.width()), uint32_t(plan.streamLogical.height()),
                                                                   wl_fixed_from_double(sendScale), Impl::pointerMode(pointerHidden));
            d_->listen(d_->stream);
            return;
        }
        // Fallback when no single aligned output plan applies (spanning outputs,
        // sub-100% output on v5+, or overlapping higher-scale output): predict
        // KWin's stream texture size so recordings still crop odd physical axes
        // to even dimensions and set the true physical canvas.
        const double sendScale = kwinChooses ? 0.0 : kdeRegionKwinScale(logical, infos);
        const double effectiveScale = kwinChooses
            ? kdeRegionKwinScale(logical, infos)
            : wl_fixed_to_double(wl_fixed_from_double(sendScale));
        d_->pending.streamSize = kdeFallbackRegionSize(logical, effectiveScale);
        debugLog(QStringLiteral("kde screencast: region %1,%2 %3x%4 fallback (%5x%6) scale %7 (asked %8), pointer %9")
                     .arg(logical.x()).arg(logical.y()).arg(logical.width()).arg(logical.height())
                     .arg(d_->pending.streamSize.width()).arg(d_->pending.streamSize.height())
                     .arg(effectiveScale, 0, 'f', 4).arg(sendScale).arg(pointerHidden ? "hidden" : "embedded"));
        d_->stream = zkde_screencast_unstable_v1_stream_region(d_->screencast, logical.x(), logical.y(), uint32_t(logical.width()), uint32_t(logical.height()), wl_fixed_from_double(sendScale), Impl::pointerMode(pointerHidden));
        d_->listen(d_->stream);
        return;
    }
    const double scale = 1.0;
    d_->stream = zkde_screencast_unstable_v1_stream_region(d_->screencast, logical.x(), logical.y(), uint32_t(logical.width()), uint32_t(logical.height()), wl_fixed_from_double(scale), Impl::pointerMode(pointerHidden));
    d_->listen(d_->stream);
}

void KdeScreencast::streamWindow(const QString& uuid, const QRect& logical, Done done, bool pointerHidden) {
    QJsonObject facts;
    QString reason;
    if (!available(facts, &reason)) { done({"recording_unsupported", putgd::strings::record::kde_screencast::kwin_screen_casting_is_unavailable_reason(reason), {}}, {}); return; }
    if (d_->done || d_->stream) { done({"recording_state", putgd::strings::record::kde_screencast::a_kwin_screen_cast_is(), {}}, {}); return; }
    d_->watchingOutput = false;
    d_->watchedOutputId = 0;
    std::vector<KdeOutputInfo> infos;
    infos.reserve(size_t(d_->outputs.size()));
    for (const auto* o : std::as_const(d_->outputs))
        infos.push_back({o->logical, kdeOutputPhysicalSize(o->mode, Impl::isTurned(*o)), Impl::outputScale(*o)});
    const double scale = kdeWindowOutputScale(logical, infos);
    d_->pending = {0, logical, putgd::strings::record::kde_screencast::window_uuid(uuid), {}, {}, scale};
    if (scale > 0.0) {
        debugLog(QStringLiteral("kde screencast: window %1 logical %2,%3 %4x%5 scale %6, pointer %7")
                     .arg(uuid)
                     .arg(logical.x()).arg(logical.y()).arg(logical.width()).arg(logical.height())
                     .arg(scale, 0, 'f', 4).arg(pointerHidden ? "hidden" : "embedded"));
    }
    d_->done = std::move(done);
    d_->stream = zkde_screencast_unstable_v1_stream_window(d_->screencast, uuid.toUtf8().constData(), Impl::pointerMode(pointerHidden));
    d_->listen(d_->stream);
}

void KdeScreencast::close() {
    // `close` is the protocol's destructor request: it ends the stream and frees
    // the proxy, so the proxy must not be destroyed a second time.
    d_->watchingOutput = false;
    d_->watchedOutputId = 0;
    if (d_->stream) { zkde_screencast_stream_unstable_v1_close(d_->stream); d_->stream = nullptr; if (d_->display) wl_display_flush(d_->display); debugLog("kde screencast: stream closed"); }
    if (auto done = std::exchange(d_->done, {})) done({"cancelled", putgd::strings::record::failure::screencast_cancelled(), {}}, {});
}
}
