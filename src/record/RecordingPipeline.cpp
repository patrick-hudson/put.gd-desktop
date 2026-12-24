#include "RecordingPipeline.h"
#include "ImageCopySource.h"
#include <QPointer>
#include "DebugLog.h"
#include "WaylandAcquisition.h"
#include "PipeWireSource.h"
#include "SourceDescription.h"
#include "core/RecordingModel.h"
#include "core/CpuShare.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QElapsedTimer>
#include <QStorageInfo>
#include <QThread>
#include <algorithm>
#include <limits>
#include <gst/video/video.h>
#include <ctime>
#include <poll.h>
#include <cstring>
#include "putgd/strings/record.h"

namespace putgd::record {
namespace {
struct ProbeContext { PauseTimeline* timeline; void* rebase; bool audio; void* repeats = nullptr; RecordingPipeline* pipeline = nullptr; };
QString shellQuote(const QString& value) { QString s = value; s.replace('\\', "\\\\").replace('"', "\\\""); return '"' + s + '"'; }
int bitrateKbps(const QSize& size, int fps) {
    // About 0.1 bit per pixel per frame, bounded for tiny and huge canvases.
    const double kbps = double(size.width()) * size.height() * fps * 0.1 / 1000.0;
    return int(std::clamp(kbps, 1500.0, 20000.0));
}
// Threads for the CPU stages: enough to keep up with the frame rate, never
// the whole machine, so the desktop being recorded keeps its own cores.
// Unhinged mode (#1937) gives them every CPU.
int cpuThreads(int minimum, int maximum, bool allCores) { return cpu::share(minimum, maximum, allCores); }
// x264's presets at the pixel rate: a 1080p30 region takes veryfast; above
// about 1440p30 or 1080p60 superfast, above 1440p60 ultrafast, so a software
// encode stays real time on the lab's four-core machines at 60 fps too.
QString x264Preset(const QSize& size, int fps) {
    const double pixelRate = double(size.width()) * size.height() * fps;
    if (pixelRate > 2560.0 * 1440 * 45) return QStringLiteral("ultrafast");
    if (pixelRate > 1920.0 * 1080 * 45) return QStringLiteral("superfast");
    return QStringLiteral("veryfast");
}
// The bundled va encoders stamp their output start + N frames whatever the
// input PTS said (vaapih264enc, x264enc and openh264enc keep the input PTS),
// so a capture that drops repeats must restore each output buffer's time.
bool encoderRestamps(const QString& name) { return name == "vah264lpenc" || name == "vah264enc"; }
QString encoderDescription(const QString& name, int kbps, int fps, const QSize& size, bool allCores) {
    const int keyint = std::max(1, fps * 2);
    if (encoderRestamps(name)) return QStringLiteral("%1 bitrate=%2 key-int-max=%3 b-frames=0").arg(name).arg(kbps).arg(keyint);
    // Intel's iHD driver refuses CBR and VBR for this element; constant QP is the one mode every VA driver has.
    if (name == "vaapih264enc") return QStringLiteral("vaapih264enc rate-control=cqp init-qp=24 keyframe-period=%1").arg(keyint);
    // A recording has no latency budget: frame threads (one frame in flight
    // per thread) and a short lookahead encode far more frames per second
    // than zerolatency's two sliced threads did, which stalled the capture at
    // 1080p and above and made clips choppy. EOS flushes the frames in flight.
    if (name == "x264enc") return QStringLiteral("x264enc speed-preset=%1 bitrate=%2 key-int-max=%3 bframes=0 threads=%4 sliced-threads=false rc-lookahead=10 sync-lookahead=0").arg(x264Preset(size, fps)).arg(kbps).arg(keyint).arg(cpuThreads(2, 8, allCores));
    if (name == "openh264enc") return QStringLiteral("openh264enc bitrate=%1 gop-size=%2 complexity=low multi-thread=%3").arg(qint64(kbps) * 1000).arg(keyint).arg(cpuThreads(2, 4, allCores));
    return name;
}
// Capture and encoding run in their own threads. The capture queue leaks its
// oldest frame when the stages behind it fall behind, so the source (and, for a
// PipeWire stream, the compositor waiting for its buffers back) never blocks on
// the encoder; videorate after the colour conversion restores the constant
// frame rate by repeating converted frames, so a source slower than the clip
// (a compositor that sends only changes, or the adaptive rate) converts only
// the frames it delivered (#984). Encoded
// output is queued before the muxer, which also waits on the audio branch.
constexpr int kCaptureQueueBuffers = 3, kStartupQueueMaxExtraBuffers = 6;
constexpr qint64 kLargeStreamPixels = 1920LL * 1080, kStartupQueueMaxExtraBytes = 200'000'000, kStartupQueueMinFreeBytes = 1024LL * 1024 * 1024, kStartupQueueMinMs = 3000, kStartupQueueMaxMs = 5000;
qint64 availableMemoryBytes() {
    QFile meminfo(QStringLiteral("/proc/meminfo"));
    if (!meminfo.open(QIODevice::ReadOnly)) return -1;
    // /proc/meminfo reports size 0, so QFile::atEnd() is true before reading; readAll() drains it.
    for (const QByteArray& line : meminfo.readAll().split('\n')) {
        if (!line.startsWith("MemAvailable:")) continue;
        const auto parts = line.simplified().split(' ');
        bool ok = false;
        const qint64 kib = parts.size() >= 2 ? parts[1].toLongLong(&ok) : -1;
        return ok && kib >= 0 ? kib * 1024 : -1;
    }
    return -1;
}
QString captureQueue() { return QStringLiteral(" ! queue name=cq leaky=downstream max-size-buffers=%1 max-size-bytes=0 max-size-time=0").arg(kCaptureQueueBuffers); }
QString encodeQueue() { return QStringLiteral(" ! queue name=eq max-size-buffers=3 max-size-bytes=0 max-size-time=0"); }
QString convert(const QString& gpuConverter, bool allCores) {
    if (gpuConverter.isEmpty()) return QStringLiteral(" ! videoconvert name=vconv n-threads=%1").arg(cpuThreads(2, 4, allCores));
    // Test-only seam: a multi-element or parameterized override fragment is spliced as given.
    if (gpuConverter.contains(' ') || gpuConverter.contains('!')) return QStringLiteral(" ! ") + gpuConverter;
    // Pin system-memory video/x-raw ahead of vapostproc so throttled PipeWire
    // streams cannot negotiate DMA_DRM (which bypasses stampFrame and tagRgbColorimetry).
    return QStringLiteral(" ! video/x-raw ! %1 name=vconv").arg(gpuConverter);
}
bool hasGstElement(const QString& name) {
    if (name.isEmpty()) return false;
    GstElementFactory* factory = gst_element_factory_find(name.toUtf8().constData());
    if (!factory) return false;
    gst_object_unref(factory);
    return true;
}
QString encoderFormat(const QString& name) { return name.startsWith("va") ? QStringLiteral("NV12") : QStringLiteral("I420"); }
// Keep the BT.709 YUV matrix with sRGB transfer and BT.709 primaries on VA-API
// output at every size. Below 720p, vapostproc defaults to smpte170m (BT.601)
// while keeping sRGB transfer and BT.709 primaries; Intel iHD still converts
// with the BT.709 matrix and shifts red/green by ~23, while plain bt709
// (transfer=bt709) triggers an sRGB-to-BT.709 gamma lift on Mesa AMD
// (mid-gray 128->135).
QString gpuOutputColorimetry() {
    GstVideoColorimetry colorimetry{};
    colorimetry.range = GST_VIDEO_COLOR_RANGE_16_235;
    colorimetry.matrix = GST_VIDEO_COLOR_MATRIX_BT709;
    colorimetry.transfer = GST_VIDEO_TRANSFER_SRGB;
    colorimetry.primaries = GST_VIDEO_COLOR_PRIMARIES_BT709;
    gchar* text = gst_video_colorimetry_to_string(&colorimetry);
    if (!text) return {};
    const QString out = QString::fromUtf8(text);
    g_free(text);
    return out;
}
QString audioDescription(const QString& name) {
    if (name == "avenc_aac" || name == "fdkaacenc" || name == "voaacenc") return name + " bitrate=128000";
    return name;
}
// #1364: the microphone, alone or mixed with the system audio. Each capture
// branch is converted to one fixed raw format and passes a tap (clock guard,
// level meter, the gate that silences a lost microphone); audiomixer places
// the two by their timestamps, which both sources take from the pipeline
// clock, and waits `latency` for a late branch before it mixes without it.
const char* mixFormat = "audio/x-raw,format=F32LE,layout=interleaved,rate=48000,channels=2";
QString captureBranch(const char* source, const char* tap, const QString& device) {
    // The microphone's stream is pinned to its device (see pinnedStream in Microphones.h): when the
    // device goes, the sound server leaves the stream unlinked instead of moving it to the default
    // input, which may be an output's monitor. System audio keeps the server's own routing.
    //
    // The microphone is never the pipeline's clock. An audio source offers its own clock, counted in
    // the samples it has read, and a pipeline takes it when nothing nearer the sinks offers one. PipeWire
    // and image-copy pipelines are given the system clock in launch(); an X11 one is not, and ximagesrc
    // has no clock, so a recording with the microphone alone ran on the microphone's. A microphone that
    // goes away reads no more samples: its clock stopped, ximagesrc waited for a frame time that never
    // came and the clip ended where the microphone did (measured on Mint 22, PipeWire 1.0.5: 6.2 s kept
    // of 14 s recorded). Without the offer an X11 pipeline runs on the system audio's clock or the system
    // clock, as a recording without a microphone does, and this source follows it.
    const QString pin = QByteArrayView(source) == "msrc" ? QStringLiteral(" provide-clock=false stream-properties=\"%1\"").arg(QLatin1String(pinnedStream)) : QString();
    return QStringLiteral(" pulsesrc name=%1 device=%2%5 ! audioconvert ! audioresample ! %3 ! identity name=%4 silent=true").arg(QString::fromLatin1(source), shellQuote(device), QString::fromLatin1(mixFormat), QString::fromLatin1(tap), pin);
}
QString audioEncodeBranch(const QString& audioEncoder) {
    return QStringLiteral(" ! audioconvert ! audio/x-raw,rate=48000,channels=2 ! %1 name=aenc ! aacparse ! queue name=aq max-size-buffers=0 max-size-bytes=0 max-size-time=2000000000 ! mux.").arg(audioDescription(audioEncoder));
}
// The element's running time now, or -1 before it has a clock.
gint64 runningNow(GstElement* element) {
    GstClock* clock = element ? gst_element_get_clock(element) : nullptr;
    if (!clock) return -1;
    const gint64 now = gint64(gst_clock_get_time(clock)) - gint64(gst_element_get_base_time(element));
    gst_object_unref(clock);
    return now;
}
gint64 runningNow(GstPad* pad) { return runningNow(GST_ELEMENT(GST_PAD_PARENT(pad))); }
gint64 monotonicNow() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return gint64(now.tv_sec) * GST_SECOND + now.tv_nsec;
}
}

void RecordingPipeline::Spread::add(gint64 value) {
    min = count ? std::min(min, value) : value;
    max = count ? std::max(max, value) : value;
    sum += value;
    ++count;
}
QString RecordingPipeline::Spread::text() const {
    if (!count) return QStringLiteral("none");
    return QStringLiteral("%1/%2/%3 ms (n=%4)").arg(double(min) / 1e6, 0, 'f', 1).arg(double(sum) / double(count) / 1e6, 0, 'f', 1).arg(double(max) / 1e6, 0, 'f', 1).arg(count);
}

RecordingPipeline::RecordingPipeline(QObject* parent) : QObject(parent), bus_(this), progress_(this) {
    bus_.setInterval(50);
    connect(&bus_, &QTimer::timeout, this, &RecordingPipeline::poll);
}
RecordingPipeline::~RecordingPipeline() { tearDown(); }

GstPadProbeReturn RecordingPipeline::probe(GstPad* pad, GstPadProbeInfo* info, gpointer user) {
    auto* context = static_cast<ProbeContext*>(user);
    auto* rebase = static_cast<Rebase*>(context->rebase);
    GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer || !GST_BUFFER_PTS_IS_VALID(buffer)) return GST_PAD_PROBE_OK;
    const gint64 now = runningNow(pad);
    gint64 pts = gint64(GST_BUFFER_PTS(buffer));
    // Only the audio branch stamps with a device clock that can run away (#129).
    if (context->audio) pts = rebase->clock.apply(pts, GST_BUFFER_DURATION_IS_VALID(buffer) ? gint64(GST_BUFFER_DURATION(buffer)) : 0, now);
    // What was captured while paused is dropped and what follows moves back by
    // the paused time, the same for both tracks. Video frames are instants; an
    // audio buffer reaching into a pause is dropped whole, and the export fills
    // the hole that leaves with silence.
    const gint64 duration = context->audio && GST_BUFFER_DURATION_IS_VALID(buffer) ? gint64(GST_BUFFER_DURATION(buffer)) : 0;
    const auto mapped = context->audio ? context->timeline->map(pts, duration) : context->timeline->mapFrame(pts);
    if (!mapped) return GST_PAD_PROBE_DROP;
    if (now >= 0) rebase->lateness.add(now - pts);
    const gint64 offset = gint64(GST_BUFFER_PTS(buffer)) - *mapped;
    const gint64 shifted = std::max<gint64>(0, *mapped);
    // Encoders may carry a constant timestamp offset (the VA encoders add an
    // hour); durations are measured from the first retained buffer. A skipped
    // repeat still counts here: the clip's timeline runs through it.
    if (rebase->firstPassed.load() < 0) rebase->firstPassed.store(shifted);
    rebase->lastPassed.store(shifted);
    // After the adaptive rate stepped down, videorate's repeats (its GAP-flagged
    // duplicates of the last kept frame) stay out of the encoder (#1045). At
    // start, also skip videorate's initial GAP backfill burst between frame 0
    // (at t=0, preserving early audio) and the first live change (#3519). While
    // a click's ring is opening they are frames of its animation and are kept (#1364).
    auto* repeats = static_cast<RepeatSkip*>(context->repeats);
    const bool ring = context->pipeline && context->pipeline->clicks_.active(pts);
    const bool startupSkip = repeats && repeats->startupGap.load() && rebase->passed.load() == 1;
    if (repeats && (repeats->dropping.load() || startupSkip) && !ring && GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_GAP)) {
        if (startupSkip) repeats->stepped.store(true);
        repeats->skipped.fetch_add(1);
        return GST_PAD_PROBE_DROP;
    }
    buffer = gst_buffer_make_writable(buffer);
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    if (!buffer) return GST_PAD_PROBE_DROP;
    if (ring) {
        // The ring's own picture takes the frame's place (and its reference).
        buffer = drawClicks(context->pipeline, pad, buffer, pts);
        GST_PAD_PROBE_INFO_DATA(info) = buffer;
    }
    GST_BUFFER_PTS(buffer) = GstClockTime(shifted);
    if (GST_BUFFER_DTS_IS_VALID(buffer)) GST_BUFFER_DTS(buffer) = GstClockTime(std::max<gint64>(0, gint64(GST_BUFFER_DTS(buffer)) - offset));
    if (rebase->passed.fetch_add(1) >= 1 && repeats) repeats->startupGap.store(false);
    if (repeats && repeats->restamps) { std::lock_guard lock(repeats->mutex); repeats->inEncoder.push_back(shifted); }
    return GST_PAD_PROBE_OK;
}

// The va encoders stamp their output contiguously, one frame after another
// whatever the input PTS said. Once repeats are skipped each output buffer takes
// back the time of the input it came from (in order: b-frames=0), kept at
// the encoder's own constant offset (#1045). Before the step the encoder's
// own stamps stand, as for every recording that never lowers its rate.
GstPadProbeReturn RecordingPipeline::restoreEncodedTime(GstPad*, GstPadProbeInfo* info, gpointer user) {
    auto* repeats = static_cast<RepeatSkip*>(user);
    GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer || !GST_BUFFER_PTS_IS_VALID(buffer)) return GST_PAD_PROBE_OK;
    gint64 input = -1;
    { std::lock_guard lock(repeats->mutex); if (!repeats->inEncoder.empty()) { input = repeats->inEncoder.front(); repeats->inEncoder.pop_front(); } }
    if (input < 0) return GST_PAD_PROBE_OK;
    const gint64 output = gint64(GST_BUFFER_PTS(buffer));
    const bool stepped = repeats->stepped.load();
    // A step before the encoder's first output still needs its constant offset.
    if (!stepped || !repeats->offsetKnown) { repeats->encoderOffset = output - input; repeats->offsetKnown = true; }
    if (!stepped) return GST_PAD_PROBE_OK;
    buffer = gst_buffer_make_writable(buffer);
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    if (!buffer) return GST_PAD_PROBE_DROP;
    const gint64 restored = input + repeats->encoderOffset;
    GST_BUFFER_PTS(buffer) = GST_BUFFER_DTS(buffer) = GstClockTime(restored);
    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn RecordingPipeline::stampFrame(GstPad* pad, GstPadProbeInfo* info, gpointer user) {
    auto* clock = static_cast<FrameClock*>(user);
    GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer) return GST_PAD_PROBE_OK;
    if (clock->sizeMismatch && clock->sizeMismatch->load()) return GST_PAD_PROBE_DROP;
    if (!clock->sizeChecked && clock->expectedSize.isValid()) {
        if (GstCaps* caps = gst_pad_get_current_caps(pad)) {
            GstVideoInfo video;
            if (gst_video_info_from_caps(&video, caps)) {
                clock->sizeChecked = true;
                const QSize actual(GST_VIDEO_INFO_WIDTH(&video), GST_VIDEO_INFO_HEIGHT(&video));
                if (actual != clock->expectedSize) {
                    if (clock->sizeMismatch) clock->sizeMismatch->store(true);
                    debugLog(QStringLiteral("pipewire: frame size %1x%2 does not match expected %3x%4")
                                 .arg(actual.width()).arg(actual.height())
                                 .arg(clock->expectedSize.width()).arg(clock->expectedSize.height()));
                    if (GstObject* parent = gst_pad_get_parent(pad)) {
                        const QByteArray message = putgd::strings::record::recording_pipeline::stream_frame_size_mismatch().toUtf8();
                        GST_ELEMENT_ERROR(GST_ELEMENT(parent), STREAM, FORMAT,
                                          ("%s", message.constData()),
                                          ("got %dx%d, expected %dx%d", actual.width(), actual.height(),
                                           clock->expectedSize.width(), clock->expectedSize.height()));
                        gst_object_unref(parent);
                    }
                    gst_caps_unref(caps);
                    return GST_PAD_PROBE_DROP;
                }
            }
            gst_caps_unref(caps);
        }
    }
    const gint64 running = runningNow(pad);
    if (running < 0) return GST_PAD_PROBE_OK;
    // The adaptive rate lowers the lock's period; its tolerance stays the
    // configured frame's, so frames at the old pace fall early and are dropped.
    if (clock->gate) {
        clock->gate->delivered.fetch_add(1);
        if (const gint64 period = clock->gate->periodNs.load(); period > 0) clock->lock.periodNs = period;
    }
    const gint64 headerPts = GST_BUFFER_PTS_IS_VALID(buffer) ? gint64(GST_BUFFER_PTS(buffer)) : -1;
    if (headerPts >= 0 && headerPts == clock->headerPts) ++clock->repeatedPts;
    if (headerPts >= 0) clock->headerPts = headerPts;
    if (clock->lastArrival >= 0) clock->interval.add(running - clock->lastArrival);
    clock->lastArrival = running;
    // The same content again adds nothing a repeat at the encoder would not,
    // and dropping it keeps its slot for the next new frame. The comparison is
    // exact (a small change anywhere counts) and usually stops at the first
    // differing bytes; an identical frame costs one pass over the copy.
    bool same = false;
    if (clock->lastKept) {
        GstMapInfo map, kept;
        if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
            if (gst_buffer_map(clock->lastKept, &kept, GST_MAP_READ)) {
                same = map.size == kept.size && std::memcmp(map.data, kept.data, map.size) == 0;
                gst_buffer_unmap(clock->lastKept, &kept);
            }
            gst_buffer_unmap(buffer, &map);
        }
        // A static screen's keepalive resends pass once per period so the timeline advances.
        if (same && (clock->lastPassed < 0 || running - clock->lastPassed < clock->lock.periodNs)) { ++clock->sameContents; return GST_PAD_PROBE_DROP; }
    }
    if (!same) ++clock->distinctContents;
    auto frame = pipewireFrameTime(headerPts, monotonicNow(), running, clock->previous);
    if (frame.ageNs < 0) ++clock->arrival;
    else clock->age.add(frame.ageNs);
    // Arrival is the anchor: KWin's header time is the output's previous
    // presentation, ~40 ms before the frame arrives, and recordings stamped with
    // it played the sound late (+35..+48 ms) where arrival times matched X11.
    // The cadence lock keeps that anchor and puts the stamps on the grid.
    if (!clock->compositorTimes) {
        frame = pipewireFrameTime(-1, 0, running, clock->previous);
        if (clock->locked) {
            // The image-copy source's cursor-only frame (#1364) is the recorder's own and waits
            // for its slot's time, so the screen's next change keeps the slot (see FrameLock).
            const bool own = clock->ownFrames && GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DROPPABLE);
            qint64 locked = lockedFrameTime(running, clock->previous, clock->lock, own);
            // A change right after a passed repeat takes the next slot rather
            // than waiting for the next keepalive (or missing a clip stopped first).
            if (locked < 0 && clock->lastWasRepeat && !same && !own) { locked = clock->previous + clock->lock.periodNs; ++clock->afterRepeat; }
            if (locked < 0) { ++clock->early; if (own) ++clock->ownHeld; return GST_PAD_PROBE_DROP; }
            if (clock->previous >= 0 && locked != clock->previous + clock->lock.periodNs) ++clock->resyncs;
            frame.running = locked;
        }
    }
    clock->previous = frame.running;
    clock->lastPassed = running;
    if (clock->gate) clock->gate->kept.fetch_add(1);
    clock->lastWasRepeat = same;
    // The compositor owns a handful of stream buffers (KWin offers 2-4) and
    // skips a frame whenever none is free. Copy the frame out here, on the
    // source thread, so the stream buffer goes back at once instead of waiting
    // in the capture queue and the converter; the copy is a few hundred
    // microseconds of memcpy against a frame the compositor would drop.
    // A pipewiresrc frame is a copy already (always-copy, #3745), but one the
    // element shares with its keepalive.
    GstBuffer* copy = gst_buffer_copy_deep(buffer);
    if (copy) { gst_buffer_unref(buffer); buffer = copy; }
    else {
        // make_writable consumes the reference and returns null when it cannot copy.
        buffer = gst_buffer_make_writable(buffer);
        if (!buffer) { GST_PAD_PROBE_INFO_DATA(info) = nullptr; return GST_PAD_PROBE_DROP; }
    }
    // The mark was for the lock above; nothing downstream is to read it. Other sources' frames are left as they came.
    if (clock->ownFrames) GST_BUFFER_FLAG_UNSET(buffer, GST_BUFFER_FLAG_DROPPABLE);
    gst_buffer_replace(&clock->lastKept, buffer);
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    GST_BUFFER_PTS(buffer) = GST_BUFFER_DTS(buffer) = GstClockTime(frame.running);
    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn RecordingPipeline::dropSourceEos(GstPad*, GstPadProbeInfo* info, gpointer) {
    GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
    return event && GST_EVENT_TYPE(event) == GST_EVENT_EOS ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
}

GstPadProbeReturn RecordingPipeline::tagRgbColorimetry(GstPad*, GstPadProbeInfo* info, gpointer) {
    GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
    if (!event || GST_EVENT_TYPE(event) != GST_EVENT_CAPS) return GST_PAD_PROBE_OK;
    GstCaps* caps = nullptr;
    gst_event_parse_caps(event, &caps);
    if (!caps || !gst_caps_is_fixed(caps)) return GST_PAD_PROBE_OK;
    GstStructure* s = gst_caps_get_structure(caps, 0);
    if (!s || gst_structure_has_field(s, "colorimetry")) return GST_PAD_PROBE_OK;
    GstVideoInfo video;
    if (!gst_video_info_from_caps(&video, caps) || !GST_VIDEO_INFO_IS_RGB(&video)) return GST_PAD_PROBE_OK;
    GstCaps* tagged = gst_caps_copy(caps);
    gst_structure_set(gst_caps_get_structure(tagged, 0), "colorimetry", G_TYPE_STRING, "sRGB", nullptr);
    GstEvent* replaced = gst_event_new_caps(tagged);
    gst_event_set_seqnum(replaced, gst_event_get_seqnum(event));
    gst_caps_unref(tagged);
    gst_event_unref(event);
    GST_PAD_PROBE_INFO_DATA(info) = replaced;
    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn RecordingPipeline::widenCaptureQueue(GstPad*, GstPadProbeInfo* info, gpointer user) {
    auto* state = static_cast<CaptureQueueProbe*>(user);
    if (state->applied.load()) return GST_PAD_PROBE_OK;
    GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
    if (!event || GST_EVENT_TYPE(event) != GST_EVENT_CAPS) return GST_PAD_PROBE_OK;
    GstCaps* caps = nullptr;
    gst_event_parse_caps(event, &caps);
    if (!caps || !gst_caps_is_fixed(caps)) return GST_PAD_PROBE_OK;
    GstVideoInfo video;
    if (!gst_video_info_from_caps(&video, caps)) return GST_PAD_PROBE_OK;
    if (state->applied.exchange(true)) return GST_PAD_PROBE_OK;
    const QSize stream(GST_VIDEO_INFO_WIDTH(&video), GST_VIDEO_INFO_HEIGHT(&video));
    const QSize encoded = state->cropSize.isValid() ? state->cropSize : stream;
    const auto startup = startupCaptureQueue(encoded, stream, availableMemoryBytes());
    if (startup.buffers > kCaptureQueueBuffers && state->queue) {
        g_object_set(state->queue, "max-size-buffers", guint(startup.buffers), "max-size-bytes", guint(startup.maxBytes), nullptr);
        state->widenedAtNs.store(monotonicNow());
        state->widened.store(true);
        debugLog(QStringLiteral("capture queue: widened to %1 buffers (%2 MB cap) for %3x%4 startup")
                     .arg(startup.buffers).arg(double(startup.maxBytes) / 1e6, 0, 'f', 1).arg(stream.width()).arg(stream.height()));
    }
    return GST_PAD_PROBE_OK;
}

GstPadProbeReturn RecordingPipeline::applyCropMeta(GstPad* pad, GstPadProbeInfo* info, gpointer user) {
    auto* follow = static_cast<CropFollow*>(user);
    GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    const GstVideoCropMeta* meta = buffer ? gst_buffer_get_video_crop_meta(buffer) : nullptr;
    if (!meta || !follow->crop) return GST_PAD_PROBE_OK;
    const QRect region(int(meta->x), int(meta->y), int(meta->width), int(meta->height));
    // Applied here, so no later element crops the frame a second time.
    buffer = gst_buffer_make_writable(buffer);
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    if (!buffer) return GST_PAD_PROBE_DROP;
    if (GstVideoCropMeta* own = gst_buffer_get_video_crop_meta(buffer)) gst_buffer_remove_meta(buffer, &own->meta);
    if (region == follow->applied) return GST_PAD_PROBE_OK;
    GstCaps* caps = gst_pad_get_current_caps(pad);
    GstVideoInfo video;
    const bool known = caps && gst_video_info_from_caps(&video, caps);
    if (caps) gst_caps_unref(caps);
    if (!known) return GST_PAD_PROBE_OK;
    // videocrop takes new margins on its next buffer (this one) and renegotiates;
    // the scaler behind it keeps the encoder's canvas.
    const auto margins = cropMargins(QSize(GST_VIDEO_INFO_WIDTH(&video), GST_VIDEO_INFO_HEIGHT(&video)), region);
    g_object_set(follow->crop, "left", margins.left, "top", margins.top, "right", margins.right, "bottom", margins.bottom, nullptr);
    follow->applied = region;
    ++follow->changes;
    return GST_PAD_PROBE_OK;
}

void RecordingPipeline::attachSourceProbes(GstElement* source, bool stamped, bool guardEos) {
    GstPad* pad = source ? gst_element_get_static_pad(source, "src") : nullptr;
    if (!pad) return;
    if (stamped) gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &RecordingPipeline::stampFrame, &frameClock_, nullptr);
    // ximagesrc (and the legacy PipeWire lab mode): the rate gate drops frames before the capture queue.
    else gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &RecordingPipeline::gateFrame, &gate_, nullptr);
    if (guardEos) gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, &RecordingPipeline::dropSourceEos, nullptr, nullptr);
    gst_object_unref(pad);
}

GstPadProbeReturn RecordingPipeline::gateFrame(GstPad*, GstPadProbeInfo* info, gpointer user) {
    auto* gate = static_cast<RateGate*>(user);
    GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer || !GST_BUFFER_PTS_IS_VALID(buffer)) return GST_PAD_PROBE_OK;
    gate->delivered.fetch_add(1);
    // At a lowered rate a frame is kept once a period has passed since the
    // last kept one, less half a configured frame for the grab's jitter.
    const gint64 pts = gint64(GST_BUFFER_PTS(buffer));
    if (gate->lastKept >= 0 && pts >= gate->lastKept && pts - gate->lastKept < gate->periodNs.load() - gate->toleranceNs) return GST_PAD_PROBE_DROP;
    gate->lastKept = pts;
    gate->kept.fetch_add(1);
    return GST_PAD_PROBE_OK;
}

GstBuffer* RecordingPipeline::drawClicks(RecordingPipeline* self, GstPad* pad, GstBuffer* buffer, gint64 runningNs) {
    auto& frame = self->clickFrame_;
    GstCaps* caps = gst_pad_get_current_caps(pad);
    GstVideoInfo video;
    const bool described = caps && gst_video_info_from_caps(&video, caps);
    if (caps) gst_caps_unref(caps);
    if (!described) return buffer;
    if (!frame.known) {
        // Once per capture, on the streaming thread: the encoder's negotiated input.
        frame.width = GST_VIDEO_INFO_WIDTH(&video);
        frame.height = GST_VIDEO_INFO_HEIGHT(&video);
        frame.nv12 = GST_VIDEO_INFO_FORMAT(&video) == GST_VIDEO_FORMAT_NV12;
        frame.known = true;
        frame.drawable = frame.nv12 || GST_VIDEO_INFO_FORMAT(&video) == GST_VIDEO_FORMAT_I420;
    }
    if (!frame.drawable) return buffer;
    // A ring's frame is a picture of its own in plain memory: the frame is copied out and the rings
    // are drawn on the copy. Drawing in place is not safe. The frame may share its pixels with the
    // one before it (a repeat), and it may live in the encoder's own memory: a VA encoder hands its
    // surface pool to the converter, and a surface mapped to change a few pixels came back holding
    // nothing else (a green frame with the ring on it, measured with vah264lpenc on Intel).
    GstVideoFrame source;
    if (!gst_video_frame_map(&source, &video, buffer, GST_MAP_READ)) return buffer;
    GstBuffer* picture = gst_buffer_new_allocate(nullptr, GST_VIDEO_INFO_SIZE(&video), nullptr);
    GstVideoFrame mapped;
    if (!picture || !gst_video_frame_map(&mapped, &video, picture, GST_MAP_WRITE)) {
        gst_video_frame_unmap(&source);
        if (picture) gst_buffer_unref(picture);
        return buffer;
    }
    const bool copied = gst_video_frame_copy(&mapped, &source);
    gst_video_frame_unmap(&source);
    if (!copied) {
        gst_video_frame_unmap(&mapped);
        gst_buffer_unref(picture);
        return buffer;
    }
    const ClickOverlay::Plane luma{static_cast<std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&mapped, 0)), GST_VIDEO_FRAME_PLANE_STRIDE(&mapped, 0), frame.width, frame.height, 1, 1, 1};
    const int chromaWidth = (frame.width + 1) / 2, chromaHeight = (frame.height + 1) / 2;
    if (frame.nv12) {
        auto* interleaved = static_cast<std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&mapped, 1));
        const int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&mapped, 1);
        self->clicks_.draw(luma, {interleaved, stride, chromaWidth, chromaHeight, 2, 2, 2}, {interleaved + 1, stride, chromaWidth, chromaHeight, 2, 2, 2}, runningNs);
    } else {
        self->clicks_.draw(luma, {static_cast<std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&mapped, 1)), GST_VIDEO_FRAME_PLANE_STRIDE(&mapped, 1), chromaWidth, chromaHeight, 1, 2, 2},
                           {static_cast<std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&mapped, 2)), GST_VIDEO_FRAME_PLANE_STRIDE(&mapped, 2), chromaWidth, chromaHeight, 1, 2, 2}, runningNs);
    }
    gst_video_frame_unmap(&mapped);
    // Times and flags come along; the original's layout metadata describes its own memory and stays behind.
    gst_buffer_copy_into(picture, buffer, GstBufferCopyFlags(GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS), 0, -1);
    // A ring's frame is a picture of its own, not a repeat to skip.
    GST_BUFFER_FLAG_UNSET(picture, GST_BUFFER_FLAG_GAP);
    gst_buffer_unref(buffer);
    return picture;
}
void RecordingPipeline::addClick(QPointF canvasPoint, int button, qint64 ageNs) {
    if (!pipeline_ || stopping_ || timeline_.paused()) return;
    const gint64 now = runningTime();
    if (now < 0) return;
    // A press reported `ageNs` ago belongs that much earlier in the clip; frames that old are still on
    // their way to the encoder (capture queue, rate, convert), so most of its ring is still drawn.
    clicks_.add(canvasPoint, button, std::max<gint64>(0, now - std::clamp<qint64>(ageNs, 0, 2'000'000'000)));
}

GstPadProbeReturn RecordingPipeline::tapAudio(GstPad* pad, GstPadProbeInfo* info, gpointer user) {
    auto* tap = static_cast<AudioTap*>(user);
    GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer) return GST_PAD_PROBE_OK;
    if (tap->lost.load()) return GST_PAD_PROBE_DROP;
    const gint64 seen = tap->buffers.fetch_add(1);
    // The sound server can move a stream whose source went away to another
    // one, the default, which may be an output's monitor: that is not this
    // microphone, so nothing more of it is recorded.
    if (tap->meter && tap->source && (seen % 5) == 4) {
        gchar* current = nullptr;
        g_object_get(tap->source, "current-device", &current, nullptr);
        const bool moved = current && *current && tap->device != current;
        g_free(current);
        if (moved) { tap->lost.store(true); return GST_PAD_PROBE_DROP; }
    }
    if (GST_BUFFER_PTS_IS_VALID(buffer) && GST_BUFFER_DURATION_IS_VALID(buffer) && tap->count < 400) {
        const gint64 at = gint64(GST_BUFFER_PTS(buffer));
        if (tap->first < 0) { tap->first = at; tap->expected = at; }
        const gint64 index = tap->count++;
        if (index < 12 || index % 25 == 0) tap->drift.append(QStringLiteral("%1:%2@%3").arg(index).arg(double(at - tap->expected) / 1e6, 0, 'f', 1).arg(double(at) / 1e6, 0, 'f', 0));
        tap->expected += gint64(GST_BUFFER_DURATION(buffer));
    }
    if (GST_BUFFER_PTS_IS_VALID(buffer)) {
        const gint64 pts = gint64(GST_BUFFER_PTS(buffer));
        const gint64 guarded = tap->clock.apply(pts, GST_BUFFER_DURATION_IS_VALID(buffer) ? gint64(GST_BUFFER_DURATION(buffer)) : 0, runningNow(pad));
        if (guarded != pts) {
            buffer = gst_buffer_make_writable(buffer);
            GST_PAD_PROBE_INFO_DATA(info) = buffer;
            if (!buffer) return GST_PAD_PROBE_DROP;
            GST_BUFFER_PTS(buffer) = GstClockTime(std::max<gint64>(0, guarded));
        }
    }
    if (tap->meter) return LevelMeter::probe(pad, info, &tap->level);
    return GST_PAD_PROBE_OK;
}

QString RecordingPipeline::gpuConverterFor(const QString& encoder) {
    if (encoder == "vah264lpenc" || encoder == "vah264enc") return QStringLiteral("vapostproc");
    return {};
}

RecordingPipeline::CaptureQueueStartup RecordingPipeline::startupCaptureQueue(const QSize& encoded, const QSize& stream, qint64 availableBytes) {
    const qint64 encodedPixels = encoded.width() > 0 && encoded.height() > 0 ? qint64(encoded.width()) * encoded.height() : 0;
    if (encodedPixels <= kLargeStreamPixels || availableBytes < kStartupQueueMinFreeBytes) return {};
    const qint64 streamPixels = stream.width() > 0 && stream.height() > 0 ? qint64(stream.width()) * stream.height() : 0;
    const qint64 frameBytes = std::max(encodedPixels, streamPixels) * 4;
    if (frameBytes <= 0) return {};
    const qint64 extraBudget = std::min<qint64>(kStartupQueueMaxExtraBytes, (availableBytes - kStartupQueueMinFreeBytes) / 4);
    const int extra = int(std::clamp<qint64>(extraBudget / frameBytes, 0, kStartupQueueMaxExtraBuffers));
    if (extra <= 0) return {};
    const qint64 maxBytes = std::min<qint64>(qint64(kCaptureQueueBuffers + extra) * frameBytes, qint64(std::numeric_limits<guint>::max()));
    return {kCaptureQueueBuffers + extra, maxBytes};
}

QString RecordingPipeline::resolveGpuConverter(const QString& encoder) const {
    if (!gpuConverterOverride_.isEmpty()) return gpuConverterOverride_;
    if (qEnvironmentVariable("PUTGD_RECORD_GPU_CONVERT") == "off") return {};
    const QString name = gpuConverterFor(encoder);
    return hasGstElement(name) ? name : QString{};
}

bool RecordingPipeline::launch(const Options& options, const QString& encoder, const QString& audioEncoder, bool unthrottled, const QString& gpuConverter, QString& failure, QString* failedElement) {
    const QSize encoded = options.canvas.isValid() ? options.canvas : options.crop.isValid() ? options.crop.size() : options.rect.size();
    const int kbps = bitrateKbps(encoded, options.fps);
    QString description;
    // Lab A/B runs: PUTGD_RECORD_PIPEWIRE_TIMESTAMPS=legacy restores the
    // first-frame-anchored timestamps of releases before #86, =compositor maps
    // each frame's header time instead of stamping its arrival.
    const QString frameSource = options.pipewireNode && qEnvironmentVariable("PUTGD_RECORD_PIPEWIRE_TIMESTAMPS") != "legacy" ? noSyncPipeWireSource() : QString();
    // A native node: the recorder's own connection to the session daemon, held
    // until this function returns, after the source opened on its copy (#1994).
    PipeWireConnection session;
    int pipewireFd = options.pipewireFd;
    if (options.pipewireNode && pipewireFd < 0) {
        QString why;
        if (!session.open(QProcessEnvironment::systemEnvironment(), &why)) {
            failure = putgd::strings::record::recording_pipeline::pipewire_is_not_reachable(why);
            if (failedElement) *failedElement = QStringLiteral("pipewire");
            return false;
        }
        pipewireFd = session.fd();
    }
    const bool useGpuConvert = !gpuConverter.isEmpty();
    if (options.imageCopy) {
        // The stream's caps follow the source; a window that changes size is
        // scaled, borders added, into the size it started at.
        description = imageCopySourceDescription(options.imageCopy->caps()) + QStringLiteral(" ! videoscale ! video/x-raw,width=%1,height=%2,pixel-aspect-ratio=1/1")
            .arg(options.rect.width()).arg(options.rect.height()) + captureQueue();
        if (options.crop.isValid()) description += cropDescription(options.rect.size(), options.crop);
        description += convert(gpuConverter, options.allCores);
    } else if (options.pipewireNode) {
        // The stream arrives at the compositor's pace; videorate after the
        // conversion holds the configured frame rate, and a region is cropped
        // out of the shared monitor (crop values are stream-relative) before
        // the colour conversion, so only the recorded pixels are converted.
        description = pipewireSourceDescription(frameSource.isEmpty() ? QStringLiteral("pipewiresrc") : frameSource, options.pipewireNode, pipewireFd, frameSource.isEmpty(), true)
            + (unthrottled ? pipewireUnthrottledCaps() : QString()) + captureQueue();
        if (options.crop.isValid()) description += cropDescription(options.rect.size(), options.crop);
        // A window stream: square pixels, the window's place in each frame
        // (Mutter), then its frames, whatever their size after a resize,
        // letterboxed into the canvas. Without the square-pixel filter a
        // renegotiation fixates the aspect ratio the scaler offers, one that
        // stretches the new size onto the canvas instead of adding borders.
        if (options.canvas.isValid()) description += QStringLiteral(" ! video/x-raw,pixel-aspect-ratio=1/1");
        if (options.followCrop) description += QStringLiteral(" ! videocrop name=wcrop");
        // With GPU conversion (#3519), place videoscale before the VA
        // postprocessor so unresized window frames pass through at zero cost,
        // resized frames get true black borders (vapostproc add-borders fills
        // green on Mesa), and vapostproc stays directly coupled to the VA
        // encoder's surface pool.
        if (options.canvas.isValid() && useGpuConvert)
            description += QStringLiteral(" ! videoscale n-threads=%1 add-borders=true ! video/x-raw,width=%2,height=%3,pixel-aspect-ratio=1/1")
                               .arg(cpuThreads(2, 4, options.allCores)).arg(options.canvas.width()).arg(options.canvas.height());
        description += convert(gpuConverter, options.allCores);
        if (options.canvas.isValid() && !useGpuConvert)
            description += QStringLiteral(" ! videoscale add-borders=true ! video/x-raw,width=%1,height=%2,pixel-aspect-ratio=1/1").arg(options.canvas.width()).arg(options.canvas.height());
    } else {
        // ximagesrc skips frame numbers when a grab runs late, leaving gaps in
        // the timestamps. The va encoders (vah264lpenc, vah264enc) stamp their
        // output contiguously regardless, which shortened a recording by every
        // skipped frame (a 10 s capture played in 7 s on a three-monitor X11
        // desktop). videorate fills the gaps with repeats, as on Wayland.
        // Recordings draw the cursor in; the scroll capture's frame tap does not.
        description = x11SourceDescription(options.rect, options.window, options.fps, true) + captureQueue() + convert(gpuConverter, options.allCores);
    }
    // The pause probes sit on the encoders' sink pads (raw frames and samples):
    // dropping encoded buffers would leave P-frames whose references are gone,
    // which strict decoders (OpenH264 on Fedora) refuse while FFmpeg's conceals.
    // videorate after the conversion holds the configured rate for both sources.
    const QString colorimetry = useGpuConvert ? gpuOutputColorimetry() : QString();
    description += QStringLiteral(" ! videorate ! video/x-raw,format=%1%2,framerate=%3/1")
                       .arg(encoderFormat(encoder),
                            colorimetry.isEmpty() ? QString() : QStringLiteral(",colorimetry=") + colorimetry,
                            QString::number(options.fps))
                   + encodeQueue() + QStringLiteral(" ! %1 name=venc ! h264parse ! queue name=vq max-size-buffers=0 max-size-bytes=0 max-size-time=2000000000 ! matroskamux name=mux ! filesink name=sink location=%2")
                         .arg(encoderDescription(encoder, kbps, options.fps, encoded, options.allCores), shellQuote(options.output));
    const bool mixed = options.audio && options.microphone && !audioEncoder.isEmpty();
    if (mixed)
        description += QStringLiteral(" audiomixer name=amix latency=150000000") + audioEncodeBranch(audioEncoder)
            + captureBranch("asrc", "atap", options.audioDevice) + QStringLiteral(" ! queue name=asq max-size-buffers=0 max-size-bytes=0 max-size-time=1000000000 ! amix.")
            + captureBranch("msrc", "mtap", options.microphoneDevice) + QStringLiteral(" ! queue name=msq max-size-buffers=0 max-size-bytes=0 max-size-time=1000000000 ! amix.");
    else if (options.microphone && !audioEncoder.isEmpty())
        description += captureBranch("msrc", "mtap", options.microphoneDevice) + audioEncodeBranch(audioEncoder);
    else if (options.audio && !audioEncoder.isEmpty())
        description += QStringLiteral(" pulsesrc name=asrc device=%1 ! audioconvert ! audioresample ! audio/x-raw,rate=48000,channels=2 ! %2 name=aenc ! aacparse ! queue name=aq max-size-buffers=0 max-size-bytes=0 max-size-time=2000000000 ! mux.")
            .arg(shellQuote(options.audioDevice), audioDescription(audioEncoder));
    GError* error = nullptr;
    GstElement* pipeline = gst_parse_launch(description.toUtf8().constData(), &error);
    if (!pipeline || error) { failure = error ? QString::fromUtf8(error->message) : putgd::strings::record::recording_pipeline::parse_failed(); if (error) g_error_free(error); if (pipeline) gst_object_unref(pipeline); return false; }
    video_.firstPassed = -1; video_.lastPassed = -1; video_.passed = 0; video_.lateness = {}; video_.clock.reset();
    audio_.firstPassed = -1; audio_.lastPassed = -1; audio_.passed = 0; audio_.lateness = {}; audio_.clock.reset();
    for (AudioTap* tap : {&microphone_, &system_}) { tap->clock.reset(); tap->level.take(); tap->lost.store(false); tap->source = nullptr; tap->device.clear(); tap->buffers.store(0); tap->first = -1; tap->expected = 0; tap->count = 0; tap->drift.clear(); }
    microphone_.meter = true;
    clicks_.clear();
    clickFrame_ = {};
    microphoneLostReason_.clear();
    microphoneSeen_ = 0;
    microphoneQuiet_.invalidate();
    // The taps: the pipeline owns the elements; the pointers are dropped at teardown.
    auto tap = [&](const char* element, const char* source, AudioTap& state, const QString& device) {
        GstElement* identity = gst_bin_get_by_name(GST_BIN(pipeline), element);
        if (!identity) return;
        if (GstPad* pad = gst_element_get_static_pad(identity, "src")) { gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &RecordingPipeline::tapAudio, &state, nullptr); gst_object_unref(pad); }
        gst_object_unref(identity);
        if (GstElement* capture = gst_bin_get_by_name(GST_BIN(pipeline), source)) {
            // Only a source that reports its current device can tell a moved stream.
            if (g_object_class_find_property(G_OBJECT_GET_CLASS(capture), "current-device")) state.source = capture;
            gst_object_unref(capture);
        }
        state.device = device.toUtf8();
    };
    tap("mtap", "msrc", microphone_, options.microphoneDevice);
    tap("atap", "asrc", system_, options.audioDevice);
    timeline_.reset();
    timeline_.setFrameRate(options.fps);
    gst_buffer_replace(&frameClock_.lastKept, nullptr);
    frameClock_ = {};
    frameClock_.compositorTimes = qEnvironmentVariable("PUTGD_RECORD_PIPEWIRE_TIMESTAMPS") == "compositor";
    // =arrival: raw arrival times (the default before #6), for lab A/B runs.
    frameClock_.locked = qEnvironmentVariable("PUTGD_RECORD_PIPEWIRE_TIMESTAMPS") != "arrival";
    frameClock_.lock = frameLock(options.fps, options.imageCopy ? ImageCopySource::cursorIntervalNs : 0);
    frameClock_.ownFrames = options.imageCopy != nullptr;
    streamSizeMismatch_.store(false);
    frameClock_.expectedSize = options.expectedStreamSize;
    frameClock_.sizeChecked = false;
    frameClock_.sizeMismatch = &streamSizeMismatch_;
    frameClock_.gate = &gate_;
    gate_.periodNs = GST_SECOND / options.fps; gate_.delivered = 0; gate_.kept = 0; gate_.lastKept = -1; gate_.toleranceNs = GST_SECOND / options.fps / 2;
    // Lab A/B: PUTGD_RECORD_ENCODE_REPEATS=on keeps encoding videorate's repeats after a step.
    encodeRepeats_ = qEnvironmentVariable("PUTGD_RECORD_ENCODE_REPEATS") == "on";
    repeatSkip_.restamps = encoderRestamps(encoder);
    repeatSkip_.dropping = false; repeatSkip_.stepped = false; repeatSkip_.startupGap = !encodeRepeats_; repeatSkip_.skipped = 0; repeatSkip_.encoderOffset = 0; repeatSkip_.offsetKnown = false;
    { std::lock_guard lock(repeatSkip_.mutex); repeatSkip_.inEncoder.clear(); }
    // Lab A/B: PUTGD_RECORD_ADAPTIVE_RATE=off keeps the configured rate whatever the load.
    rate_ = AdaptiveRate(options.fps, options.adaptive && qEnvironmentVariable("PUTGD_RECORD_ADAPTIVE_RATE") != "off", !options.pipewireNode && !options.imageCopy);
    rateClock_.invalidate();
    rateChange_ = {};
    clockName_.clear();
    // Image-copy frames carry the compositor's CLOCK_MONOTONIC presentation
    // time, as PipeWire frames do, and take the same stamping and cadence lock.
    if (!frameSource.isEmpty() || options.imageCopy) {
        // The monotonic system clock is the compositors' frame clock, so frame
        // ages read directly; pulsesrc slaves to it rather than providing the
        // clock (pipewiresrc would otherwise offer its own stream clock).
        GstClock* system = gst_system_clock_obtain();
        gst_pipeline_use_clock(GST_PIPELINE(pipeline), system);
        gst_object_unref(system);
        GstElement* source = gst_bin_get_by_name(GST_BIN(pipeline), "src");
        attachSourceProbes(source, true, options.reopenableSource);
        if (source) gst_object_unref(source);
    } else if (GstElement* source = gst_bin_get_by_name(GST_BIN(pipeline), "src")) {
        attachSourceProbes(source, false, options.reopenableSource);
        gst_object_unref(source);
    }
    if (useGpuConvert) {
        if (GstElement* conv = gst_bin_get_by_name(GST_BIN(pipeline), "vconv")) {
            if (GstPad* pad = gst_element_get_static_pad(conv, "sink")) {
                gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, &RecordingPipeline::tagRgbColorimetry, nullptr, nullptr);
                gst_object_unref(pad);
            }
            gst_object_unref(conv);
        }
    }
    cropFollow_ = {};
    if (GstElement* crop = options.followCrop ? gst_bin_get_by_name(GST_BIN(pipeline), "wcrop") : nullptr) {
        // The pipeline owns the element; the pointer is dropped at teardown.
        cropFollow_.crop = crop;
        if (GstPad* pad = gst_element_get_static_pad(crop, "sink")) { gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &RecordingPipeline::applyCropMeta, &cropFollow_, nullptr); gst_object_unref(pad); }
        gst_object_unref(crop);
    }
    sourceLost_ = false;
    debugLog("pipeline: " + description);
    auto attach = [&](const char* element, Rebase& rebase) {
        GstElement* queue = gst_bin_get_by_name(GST_BIN(pipeline), element);
        if (!queue) return false;
        GstPad* pad = gst_element_get_static_pad(queue, "sink");
        auto* context = new ProbeContext{&timeline_, &rebase, &rebase == &audio_, &rebase == &audio_ ? nullptr : &repeatSkip_, &rebase == &audio_ ? nullptr : this};
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &RecordingPipeline::probe, context, [](gpointer data) { delete static_cast<ProbeContext*>(data); });
        gst_object_unref(pad);
        gst_object_unref(queue);
        return true;
    };
    if (!attach("venc", video_) || ((options.audio || options.microphone) && !audioEncoder.isEmpty() && !attach("aenc", audio_))) { failure = putgd::strings::record::recording_pipeline::probe_attach_failed(); gst_object_unref(pipeline); return false; }
    if (repeatSkip_.restamps) if (GstElement* venc = gst_bin_get_by_name(GST_BIN(pipeline), "venc")) {
        if (GstPad* pad = gst_element_get_static_pad(venc, "src")) { gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &RecordingPipeline::restoreEncodedTime, &repeatSkip_, nullptr); gst_object_unref(pad); }
        gst_object_unref(venc);
    }
    // Frames the capture queue had to leak: the stages behind it were slower
    // than the frame rate, and the clip repeats frames there (lab statistic).
    dropped_.store(0);
    gst_clear_object(&captureQueueProbe_.queue);
    captureQueueProbe_.cropSize = options.crop.isValid() ? options.crop.size() : QSize();
    captureQueueProbe_.applied.store(false);
    captureQueueProbe_.widened.store(false);
    captureQueueProbe_.widenedAtNs.store(0);
    if (GstElement* capture = gst_bin_get_by_name(GST_BIN(pipeline), "cq")) {
        g_signal_connect(capture, "overrun", G_CALLBACK(+[](GstElement*, gpointer user) { static_cast<std::atomic<gint64>*>(user)->fetch_add(1); }), &dropped_);
        if (options.pipewireNode) {
            captureQueueProbe_.queue = GST_ELEMENT(gst_object_ref(capture));
            if (GstElement* source = gst_bin_get_by_name(GST_BIN(pipeline), "src")) {
                if (GstPad* pad = gst_element_get_static_pad(source, "src")) {
                    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, &RecordingPipeline::widenCaptureQueue, &captureQueueProbe_, nullptr);
                    gst_object_unref(pad);
                }
                gst_object_unref(source);
            }
        }
        gst_object_unref(capture);
    }
    // A failed attempt's source error, and whether it says the stream is gone
    // (a resource error from the source on the recorder's own connection, #1994).
    QString element;
    bool sourceGone = false;
    auto noteError = [&](GstMessage* message, GError* e) {
        element = GST_MESSAGE_SRC(message) ? QString::fromUtf8(GST_OBJECT_NAME(GST_MESSAGE_SRC(message))) : QString();
        sourceGone = session.fd() >= 0 && element == "src" && e && e->domain == GST_RESOURCE_ERROR;
        if (failedElement) *failedElement = element;
    };
    // pipewiresrc's teardown after a vanished stream can stall this thread: the
    // resident hears of the failure first, and that it passed once teardown returns.
    // A daemon that hung up on the recorder's connection is the evidence that PipeWire stopped.
    auto abandon = [&] {
        debugLog("start failed: " + failure);
        if (sourceGone) {
            pollfd hangup{session.fd(), POLLRDHUP, 0};
            const bool daemonGone = ::poll(&hangup, 1, 0) > 0 && (hangup.revents & (POLLHUP | POLLRDHUP | POLLERR));
            emit sourceFailedAtStart(failure, daemonGone);
        }
        // Its thread pushes into this pipeline; the next encoder's attempt attaches it again.
        if (options.imageCopy) options.imageCopy->stop();
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_clear_object(&captureQueueProbe_.queue);
        captureQueueProbe_.widened.store(false);
        // The last frame it let through is a copy of its own, which nothing else would free.
        gst_buffer_replace(&frameClock_.lastKept, nullptr);
        gst_object_unref(pipeline);
        if (sourceGone) emit sourceFailedAtStart(QString(), false);
    };
    const auto change = gst_element_set_state(pipeline, GST_STATE_PLAYING);
    if (change == GST_STATE_CHANGE_FAILURE) {
        failure = putgd::strings::record::recording_pipeline::encoder_refused_to_start(encoder);
        GstBus* errors = gst_element_get_bus(pipeline);
        if (GstMessage* message = gst_bus_pop_filtered(errors, GST_MESSAGE_ERROR)) {
            GError* e = nullptr; gchar* debug = nullptr;
            gst_message_parse_error(message, &e, &debug);
            failure += QStringLiteral(": %1 (%2)").arg(e ? QString::fromUtf8(e->message) : QString(), QString::fromUtf8(GST_OBJECT_NAME(GST_MESSAGE_SRC(message))));
            noteError(message, e);
            if (e) g_error_free(e);
            g_free(debug);
            gst_message_unref(message);
        }
        gst_object_unref(errors);
        abandon();
        return false;
    }
    // The clip's time runs from here, and the pipeline reports PLAYING only once a frame has passed
    // through it: the frames start now, or the wait below lasts to its end and the first frame,
    // taken after it, stands still for all of it (#3100).
    if (options.imageCopy) {
        GstElement* source = gst_bin_get_by_name(GST_BIN(pipeline), "src");
        QPointer<RecordingPipeline> guard(this);
        options.imageCopy->attach(source, [guard](Error error) {
            QMetaObject::invokeMethod(guard, [guard, error] { if (guard) emit guard->imageCopyLost(error); }, Qt::QueuedConnection);
        });
        if (source) gst_object_unref(source);
    }
    // Live sources report ASYNC/NO_PREROLL; watch the bus briefly for a
    // negotiation or device error before accepting this encoder. A PipeWire
    // stream negotiates on its streaming thread after the pipeline is PLAYING,
    // so an unthrottled or GPU-converted request keeps watching for its refusal
    // a while longer (relaunchFallback covers one that arrives later still).
    GstBus* bus = gst_element_get_bus(pipeline);
    QElapsedTimer clock; clock.start();
    bool failed = false;
    qint64 playingAt = -1;
    const qint64 settleMs = options.pipewireNode && (unthrottled || useGpuConvert) ? 500 : 0;
    while (clock.elapsed() < 1500 && !failed) {
        if (playingAt >= 0 && clock.elapsed() - playingAt >= settleMs) break;
        GstMessage* message = gst_bus_timed_pop_filtered(bus, 100 * GST_MSECOND, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_STATE_CHANGED));
        if (!message) continue;
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
            GError* e = nullptr; gchar* debug = nullptr;
            gst_message_parse_error(message, &e, &debug);
            failure = QStringLiteral("%1: %2").arg(encoder, e ? QString::fromUtf8(e->message) : QString());
            noteError(message, e);
            if (e) g_error_free(e);
            g_free(debug);
            failed = true;
        } else if (GST_MESSAGE_SRC(message) == GST_OBJECT(pipeline)) {
            GstState current, pending;
            gst_message_parse_state_changed(message, nullptr, &current, &pending);
            if (current == GST_STATE_PLAYING && pending == GST_STATE_VOID_PENDING && playingAt < 0) { playingAt = clock.elapsed(); if (settleMs == 0) { gst_message_unref(message); break; } }
        }
        gst_message_unref(message);
    }
    gst_object_unref(bus);
    if (failed) {
        if (streamSizeMismatch_.load()) {
            failure = putgd::strings::record::recording_pipeline::stream_frame_size_mismatch();
            if (failedElement) *failedElement = QStringLiteral("size_mismatch");
        }
        abandon();
        QFile::remove(options.output);
        return false;
    }
    const QString converterName = useGpuConvert ? gpuConverter : QStringLiteral("videoconvert");
    if (GstClock* clock = gst_pipeline_get_clock(GST_PIPELINE(pipeline))) { clockName_ = QString::fromUtf8(G_OBJECT_TYPE_NAME(clock)); gst_object_unref(clock); }
    debugLog("started with " + encoder + " (convert: " + converterName + ")" + (audioEncoder.isEmpty() ? QString() : " + " + audioEncoder + (mixed ? QStringLiteral(" (system audio and microphone mixed)") : options.microphone ? QStringLiteral(" (microphone)") : QStringLiteral(" (system audio)"))) + " on " + clockName_ + (options.pipewireNode ? (unthrottled ? QStringLiteral(", max_framerate unthrottled") : QStringLiteral(", max_framerate throttled")) : QString()));
    pipeline_ = pipeline;
    options_ = options;
    converter_ = converterName;
    unthrottled_ = options.pipewireNode && unthrottled;
    gpuConvert_ = useGpuConvert;
    return true;
}

Error RecordingPipeline::start(const Options& options) {
    if (pipeline_) return {"recording_state", putgd::strings::record::recording_pipeline::the_pipeline_is_already_running(), {}};
    if (options.fps < 1 || options.output.isEmpty() || (!options.window && (options.rect.width() < 2 || options.rect.height() < 2))) return {"invalid_request", putgd::strings::record::recording_pipeline::invalid_pipeline_options(), {}};
    frameDurationNs_ = GST_SECOND / options.fps;
    output_ = options.output;
    budget_ = options.budgetBytes;
    budgetSignalled_ = false;
    diskStop_ = {};
    storageClock_.invalidate();
    stopping_ = false;
    QStringList failures;
    const bool sound = options.audio || options.microphone;
    QString audioEncoder = sound && !options.audioEncoders.isEmpty() ? options.audioEncoders.first() : QString();
    if (sound && audioEncoder.isEmpty()) return {"recording_unsupported", putgd::strings::record::recording_pipeline::no_aac_encoder_is_available(), {}};
    if (options.microphone && (options.microphoneDevice.isEmpty() || recording::monitorSourceName(options.microphoneDevice))) return {"invalid_request", putgd::strings::record::recording_pipeline::the_microphone_must_name_an(), {}};
    bool microphoneFailed = false;
    pipewireUnreachable_ = false;
    streamSizeMismatch_.store(false);
    allowGpuConvert_ = true;
    gpuConvert_ = false;
    droppedUnthrottledOnGpu_ = false;
    converter_.clear();
    if (launchAny(options, audioEncoder, failures, &microphoneFailed)) return {};
    if (pipewireUnreachable_) return pipewireUnreachable(failures);
    if (streamSizeMismatch_.load()) return {"recording_failed", putgd::strings::record::recording_pipeline::stream_frame_size_mismatch(), {{"reason", "stream_size_mismatch"}}};
    if (options.microphone && microphoneFailed) {
        // The microphone could not be opened (unplugged since the session was
        // prepared, or refused by the sound server): record without it rather
        // than not at all, and say so.
        Options without = options;
        without.microphone = false;
        const QString reason = failures.isEmpty() ? putgd::strings::record::recording_pipeline::the_microphone_could_not_be() : failures.last();
        debugLog("microphone: could not be opened (" + reason + "); recording without it");
        failures.clear();
        if (launchAny(without, without.audio ? audioEncoder : QString(), failures, nullptr)) {
            microphone_.lost.store(true);
            microphoneLostReason_ = putgd::strings::record::recording_pipeline::couldnt_open_the_microphone_recording();
            return {};
        }
        if (pipewireUnreachable_) return pipewireUnreachable(failures);
        if (streamSizeMismatch_.load()) return {"recording_failed", putgd::strings::record::recording_pipeline::stream_frame_size_mismatch(), {{"reason", "stream_size_mismatch"}}};
    }
    return {"recording_start_failed", putgd::strings::record::recording_pipeline::no_h_264_encoder_could(), {{"attempts", QJsonArray::fromStringList(failures)}}};
}
bool RecordingPipeline::launchAny(const Options& options, const QString& audioEncoder, QStringList& failures, bool* microphoneFailed) {
    // A PipeWire stream first asks for max_framerate 0/1; a compositor that
    // refuses it (Mutter's range starts at 1/1) gets the plain request. Owned
    // here: a conditional between two braced lists leaves the loop reading arrays
    // that ended with the condition, and GCC never stores their values (#1115).
    const QList<bool> requests = options.pipewireNode ? QList<bool>{true, false} : QList<bool>{false};
    for (const auto& encoder : options.encoders) {
        const QString gpuConv = allowGpuConvert_ ? resolveGpuConverter(encoder) : QString();
        const QList<bool> converters = !gpuConv.isEmpty() ? QList<bool>{true, false} : QList<bool>{false};
        for (const bool useGpu : converters) {
            for (const bool unthrottled : requests) {
                QString failure, element;
                if (launch(options, encoder, audioEncoder, unthrottled, useGpu ? gpuConv : QString(), failure, &element)) {
                    encoder_ = encoder;
                    audioEncoder_ = audioEncoder;
                    bus_.start();
                    return true;
                }
                failures.append(failure);
                // The microphone fails the same way with every video encoder.
                if (element == "msrc") { if (microphoneFailed) *microphoneFailed = true; return false; }
                // So does a session PipeWire that nothing answers on (#1994).
                if (element == "pipewire") { pipewireUnreachable_ = true; return false; }
                // And a stream whose negotiated size disagrees with the region crop.
                if (element == "size_mismatch" || streamSizeMismatch_.load()) return false;
                // A GPU converter that refused the format won't accept a throttled stream either;
                // drop straight to CPU videoconvert on this same encoder.
                if (useGpu && element == "vconv") break;
            }
        }
    }
    return false;
}
void RecordingPipeline::loseMicrophone(const QString& reason) {
    const bool first = !microphone_.lost.exchange(true) || microphoneLostReason_.isEmpty();
    if (!first) return;
    microphoneLostReason_ = reason;
    debugLog("microphone: lost during the recording (" + reason + "); the clip goes on without it");
    emit microphoneGone(reason);
}
gint64 RecordingPipeline::runningTime() const { return pipeline_ ? runningNow(pipeline_) : -1; }
Error RecordingPipeline::pause() {
    if (!pipeline_ || stopping_) return {"recording_state", putgd::strings::record::recording_pipeline::nothing_is_recording(), {}};
    timeline_.pause(std::max<gint64>(0, runningTime()));
    return {};
}
Error RecordingPipeline::resume() {
    if (!pipeline_ || stopping_) return {"recording_state", putgd::strings::record::recording_pipeline::nothing_is_recording(), {}};
    timeline_.resume(std::max<gint64>(0, runningTime()));
    return {};
}
qint64 RecordingPipeline::retainedUs() const {
    const gint64 first = video_.firstPassed.load(), last = video_.lastPassed.load();
    return last < 0 || first < 0 ? 0 : (last - first + frameDurationNs_) / 1000;
}
qint64 RecordingPipeline::fileBytes() const { return QFileInfo(output_).size(); }
RecordingStorage RecordingPipeline::storage() const {
    if (storageProbe_) return storageProbe_();
    QStorageInfo volume(QFileInfo(output_).absolutePath());
    volume.refresh();
    return {volume.isValid() && volume.isReady() ? volume.bytesAvailable() : -1,
            volume.isValid() ? volume.bytesTotal() : -1, fileBytes()};
}
qint64 RecordingPipeline::framesEncoded() const { return video_.passed.load(); }
qint64 RecordingPipeline::framesDropped() const { return dropped_.load(); }
QJsonObject RecordingPipeline::status() const {
    QJsonObject status{{"durationUs", double(retainedUs())}, {"bytes", double(fileBytes())}, {"paused", timeline_.paused()}, {"encoder", encoder_}, {"converter", converter_}, {"audioEncoder", audioEncoder_},
            {"framesEncoded", double(framesEncoded())}, {"framesDropped", double(framesDropped())}};
    // What the audio track holds, and a microphone that went away mid-recording (#1364).
    status["audioSources"] = QJsonObject{{"system", recordsSystemAudio()}, {"microphone", recordsMicrophone()}};
    if (microphone_.lost.load()) status["microphoneLost"] = microphoneLostReason_.isEmpty() ? putgd::strings::record::recording_pipeline::the_microphone_disconnected_the_rest() : microphoneLostReason_;
    // What the source delivered (a compositor sends what changed, at most its
    // own pace, #983), the frames kept for the clip before videorate's repeats,
    // the rate kept now and, after the adaptive rate lowered it, when and why.
    status["framesDelivered"] = double(gate_.delivered.load());
    status["framesCaptured"] = double(gate_.kept.load());
    status["frameRate"] = rate_.current();
    if (!rateChange_.isEmpty()) status["frameRateReduced"] = rateChange_;
    return status;
}
void RecordingPipeline::stop(std::function<void(Error, qint64)> done) {
    if (!pipeline_) { done({"recording_state", putgd::strings::record::recording_pipeline::nothing_is_recording(), {}}, 0); return; }
    if (stopping_) { done({"recording_busy", putgd::strings::record::recording_pipeline::already_stopping(), {}}, 0); return; }
    stopping_ = true;
    stopCallback_ = std::move(done);
    // What is still in flight is encoded with its repeats, so the clip ends at
    // the last slot it reached rather than at the last kept frame (#1045).
    repeatSkip_.dropping.store(false);
    repeatSkip_.startupGap.store(false);
    // Stop ends the clip now: nothing captured after it is kept, however long the
    // drain takes (a recording stopped while paused already keeps nothing after the pause).
    timeline_.pause(std::max<gint64>(0, runningTime()));
    // EOS enters each branch at the element after its source, never through the
    // sources (#129): a source takes its streaming lock for EOS, and pulsesrc holds
    // that lock while its thread waits, for audio or for room in a full audio queue,
    // so a sink monitor that stopped delivering or ran its timestamps away (a
    // suspended null sink in a VM) blocked Stop on the main thread for good. Each
    // branch gets its own thread: a branch whose thread is stuck downstream gets its
    // EOS once the other branch's EOS lets the muxer drain it, and no wait reaches
    // the main thread.
    QList<GstPad*> entries;
    for (const char* name : {"asrc", "msrc", "src"}) {
        GstElement* source = gst_bin_get_by_name(GST_BIN(pipeline_), name);
        GstPad* pad = source ? gst_element_get_static_pad(source, "src") : nullptr;
        if (GstPad* peer = pad ? gst_pad_get_peer(pad) : nullptr) entries.append(peer);
        if (pad) gst_object_unref(pad);
        if (source) gst_object_unref(source);
    }
    for (GstPad* pad : entries) drains_.emplace_back([pad] { gst_pad_send_event(pad, gst_event_new_eos()); gst_object_unref(pad); });
    // The bus poll completes on EOS. A drain that stalls anyway is bounded: the
    // capture stops and keeps what reached the file, whose Matroska index is
    // then missing but whose clusters decode.
    const quint64 generation = ++stops_;
    QTimer::singleShot(stopDrainMs, this, [this, generation] {
        if (generation != stops_ || !stopping_ || !stopCallback_) return;
        const auto retained = retainedUs();
        tearDown();
        const bool kept = retained > 0 && fileBytes() > 0;
        debugLog(kept ? QStringLiteral("stop: drain timed out; keeping the clip as written") : QStringLiteral("stop: drain timed out with nothing written"));
        auto callback = std::move(stopCallback_);
        stopCallback_ = {};
        callback(kept ? Error{} : Error{"recording_stop_timeout", putgd::strings::record::recording_pipeline::stopping_the_recording_timed_out(), {}}, retained);
    });
}
void RecordingPipeline::cancel() {
    tearDown();
    if (!output_.isEmpty()) QFile::remove(output_);
}
void RecordingPipeline::poll() {
    if (!pipeline_) return;
    GstBus* bus = gst_element_get_bus(pipeline_);
    while (GstMessage* message = gst_bus_pop_filtered(bus, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
        const auto type = GST_MESSAGE_TYPE(message);
        if (type == GST_MESSAGE_EOS) {
            gst_message_unref(message);
            const auto retained = retainedUs();
            tearDown();
            gst_object_unref(bus);
            if (stopCallback_) { auto callback = std::move(stopCallback_); stopCallback_ = {}; callback({}, retained); }
            return;
        }
        GError* e = nullptr; gchar* debug = nullptr;
        gst_message_parse_error(message, &e, &debug);
        if (streamSizeMismatch_.load()) {
            if (e) g_error_free(e);
            g_free(debug);
            gst_message_unref(message);
            const auto retained = retainedUs();
            tearDown();
            gst_object_unref(bus);
            Error error{"recording_failed", putgd::strings::record::recording_pipeline::stream_frame_size_mismatch(), {{"reason", "stream_size_mismatch"}}};
            if (stopCallback_) { auto callback = std::move(stopCallback_); stopCallback_ = {}; callback(error, retained); }
            else emit failed(error);
            return;
        }
        // A compositor that refused the unthrottled request after PLAYING, or a
        // GPU converter that refused the negotiated format on the first buffer:
        // relaunch with the fallback while nothing has been encoded yet. Leave
        // microphone disconnects and closed-window source errors to their own
        // recovery handlers below.
        const QString srcName = GST_MESSAGE_SRC(message) ? QString::fromUtf8(GST_OBJECT_NAME(GST_MESSAGE_SRC(message))) : QString();
        const bool notNegotiated = e && e->domain == GST_STREAM_ERROR && (e->code == GST_STREAM_ERROR_FORMAT || (debug && std::strstr(debug, "not-negotiated")));
        const bool skipFallback = srcName == "msrc" || (srcName == "src" && options_.reopenableSource && !notNegotiated && !unthrottled_);
        if (!skipFallback && (unthrottled_ || gpuConvert_) && !stopping_ && framesEncoded() == 0) {
            const bool dropGpu = gpuConvert_ && (!unthrottled_ || srcName == "vconv");
            const bool dropUnthrottled = unthrottled_ && !dropGpu;
            if (dropUnthrottled && gpuConvert_) droppedUnthrottledOnGpu_ = true;
            debugLog(QStringLiteral("%1 stream failed before any frame (%2); relaunching%3")
                         .arg(dropGpu ? QStringLiteral("GPU-converted") : QStringLiteral("unthrottled"),
                              e ? QString::fromUtf8(e->message) : QString(),
                              dropGpu ? QStringLiteral(" with CPU videoconvert") : QStringLiteral(" throttled")));
            if (e) g_error_free(e);
            g_free(debug);
            gst_message_unref(message);
            gst_object_unref(bus);
            if (relaunchFallback(dropGpu, dropUnthrottled)) return;
            if (pipewireUnreachable_) { emit failed(pipewireUnreachable(relaunchFailures_)); return; }
            if (streamSizeMismatch_.load()) { emit failed({"recording_failed", putgd::strings::record::recording_pipeline::stream_frame_size_mismatch(), {{"reason", "stream_size_mismatch"}}}); return; }
            emit failed({"recording_failed", putgd::strings::record::recording_pipeline::recording_failed_the_video_stream(), {{"attempts", QJsonArray::fromStringList(relaunchFailures_)}}});
            return;
        }
        // #1364: a microphone that goes away must not end or damage the recording.
        // Its source then sends EOS down its own branch; the mixer and the muxer go
        // on with what is left, and the rest of the clip is silent on that input.
        if (GST_MESSAGE_SRC(message) && QByteArrayView(GST_OBJECT_NAME(GST_MESSAGE_SRC(message))) == "msrc") {
            const QString reason = putgd::strings::record::recording_pipeline::the_microphone_disconnected_the_rest();
            debugLog(QStringLiteral("microphone: source error: %1").arg(e ? QString::fromUtf8(e->message) : QString()));
            if (e) g_error_free(e);
            g_free(debug);
            gst_message_unref(message);
            loseMicrophone(reason);
            continue;
        }
        Error error{"recording_failed", putgd::strings::record::recording_pipeline::capture_failed_message(e ? QString::fromUtf8(e->message) : QString()), {{"debug", QString::fromUtf8(debug ? debug : "").left(512)}}};
        // A window stream's source failing (the window closed, or an old
        // pipewiresrc refusing KWin's renegotiation after a resize) leaves the
        // clip open: the session reopens the source or stops. A drain already
        // under way ends without the source either way.
        if (options_.reopenableSource && GST_MESSAGE_SRC(message) && QByteArrayView(GST_OBJECT_NAME(GST_MESSAGE_SRC(message))) == "src") {
            const bool report = !stopping_ && !sourceLost_;
            sourceLost_ = true;
            debugLog(QStringLiteral("source failed%1: %2").arg(report ? QString() : QStringLiteral(" (reported)"), error.message));
            if (e) g_error_free(e);
            g_free(debug);
            gst_message_unref(message);
            if (report) { gst_object_unref(bus); emit sourceLost(error); return; }
            continue;
        }
        const auto disk = storage();
        // A previous low-space stop is context, not evidence that a later
        // encoder/source/drain error was caused by storage. Even a generic WRITE
        // failure plus low free space does not establish ENOSPC. Keep its diagnosis.
        if (e && e->domain == GST_RESOURCE_ERROR && e->code == GST_RESOURCE_ERROR_NO_SPACE_LEFT) {
            const auto cause = error.toJson();
            error = {"recording_disk_full", putgd::strings::record::recording_pipeline::the_disk_filled_up_before(), disk.toJson()};
            error.details["reason"] = "disk_space";
            error.details["finalized"] = false;
            error.details["cause"] = cause;
        }
        if (!diskStop_.isEmpty()) {
            error.details["stopDetails"] = diskStop_;
            error.details["finalized"] = false;
        }
        if (e) g_error_free(e);
        g_free(debug);
        gst_message_unref(message);
        const auto retained = retainedUs();
        tearDown();
        gst_object_unref(bus);
        if (stopCallback_) { auto callback = std::move(stopCallback_); stopCallback_ = {}; callback(error, retained); }
        else emit failed(error);
        return;
    }
    gst_object_unref(bus);
    // The tap saw the stream moved to another source: report it once.
    if (microphone_.lost.load() && microphoneLostReason_.isEmpty() && options_.microphone)
        loseMicrophone(putgd::strings::record::recording_pipeline::the_microphone_disconnected_the_rest());
    // A source that went away can also leave its stream connected to nothing:
    // no error and no buffers. An open microphone delivers buffers all the
    // time, silence included, so two seconds without one means it is gone.
    if (options_.microphone && !microphone_.lost.load() && !stopping_) {
        const gint64 seen = microphone_.buffers.load();
        if (seen != microphoneSeen_ || !microphoneQuiet_.isValid()) { microphoneSeen_ = seen; microphoneQuiet_.start(); }
        else if (seen > 0 && microphoneQuiet_.elapsed() > 2000) loseMicrophone(putgd::strings::record::recording_pipeline::the_microphone_disconnected_the_rest());
    }
    if (budgetSignalled_ || stopping_) return;
    if (captureQueueProbe_.widened.load() && captureQueueProbe_.queue) {
        const qint64 elapsedMs = (monotonicNow() - captureQueueProbe_.widenedAtNs.load()) / 1'000'000;
        if (elapsedMs >= kStartupQueueMinMs) {
            guint level = 0;
            g_object_get(captureQueueProbe_.queue, "current-level-buffers", &level, nullptr);
            if (level <= guint(kCaptureQueueBuffers) || elapsedMs >= kStartupQueueMaxMs) {
                g_object_set(captureQueueProbe_.queue, "max-size-buffers", guint(kCaptureQueueBuffers), "max-size-bytes", guint(0), nullptr);
                captureQueueProbe_.widened.store(false);
                debugLog(QStringLiteral("capture queue: restored to %1 buffers after %2 ms (level %3)").arg(kCaptureQueueBuffers).arg(elapsedMs).arg(level));
            }
        }
    }
    observeRate();
    const bool byteLimit = budget_ > 0 && fileBytes() >= budget_;
    // Refresh at a byte stop too: simultaneous pressure must name the disk,
    // rather than choosing a stale sample just inside the periodic interval.
    if (byteLimit || !storageClock_.isValid() || storageClock_.elapsed() >= RecordingStorage::pollMs) {
        storageClock_.start();
        const auto disk = storage();
        if (disk.low()) {
            diskStop_ = disk.toJson();
            diskStop_["reason"] = "disk_space";
            budgetSignalled_ = true;
            emit budgetReached(diskStop_);
            return;
        }
    }
    if (byteLimit) { budgetSignalled_ = true; emit budgetReached({}); }
}
void RecordingPipeline::observeRate() {
    if (!rate_.enabled()) return;
    if (timeline_.paused()) { rateClock_.invalidate(); return; }
    auto mark = [this] { rateMarks_ = {gate_.delivered.load(), dropped_.load(), readCpu()}; rateClock_.start(); };
    if (!rateClock_.isValid()) { mark(); return; }
    if (rateClock_.elapsed() < 1000) return;
    const gint64 elapsed = rateClock_.nsecsElapsed();
    const auto before = rateMarks_;
    mark();
    AdaptiveRate::Window window;
    window.durationNs = elapsed;
    window.sourceFrames = rateMarks_.delivered - before.delivered;
    window.leaked = rateMarks_.leaked - before.leaked;
    cpuShares(before.cpu, rateMarks_.cpu, elapsed, window.systemBusy, window.recorderCores);
    const int from = rate_.current();
    const QString against = rate_.judge(window);
    const bool lowered = rate_.observe(window);
    debugLog(QStringLiteral("rate window: %1 fps, %2 delivered and %3 leaked in %4 ms, machine %5% busy, recorder %6 cores%7")
                 .arg(from).arg(window.sourceFrames).arg(window.leaked).arg(elapsed / 1000000).arg(window.systemBusy * 100, 0, 'f', 0).arg(window.recorderCores, 0, 'f', 2)
                 .arg(against.isEmpty() ? QString() : ", against: " + against));
    if (!lowered) return;
    gate_.periodNs.store(GST_SECOND / rate_.current());
    // videorate still produces the configured rate for the clip; from here on
    // its repeats stop before the encoder and the encoder gets variable-rate
    // timestamps (#1045). The caps stay: a mid-stream rate change is refused by
    // matroskamux and would re-initialise the encoder.
    if (!encodeRepeats_) { repeatSkip_.stepped.store(true); repeatSkip_.dropping.store(true); }
    rateChange_ = {{"from", from}, {"to", rate_.current()}, {"reason", rate_.reason()}, {"atUs", double(retainedUs())}};
    debugLog(QStringLiteral("rate lowered from %1 to %2 fps (%3)").arg(from).arg(rate_.current()).arg(rate_.reason()));
}
bool RecordingPipeline::reopenSource() {
    if (!pipeline_ || stopping_ || !options_.pipewireNode) return false;
    // A native node opens on a fresh connection of the recorder's own, held
    // until the new source has opened on its copy (#1994): PipeWire that is
    // gone or restarting is a source that cannot be reopened, not a hang. It is
    // made before the old source leaves, so a stop can still drain the clip through it.
    PipeWireConnection session;
    int pipewireFd = options_.pipewireFd;
    if (pipewireFd < 0) {
        QString why;
        if (!session.open(QProcessEnvironment::systemEnvironment(), &why)) { debugLog("source reopen: PipeWire is not reachable: " + why); return false; }
        pipewireFd = session.fd();
    }
    GstElement* old = gst_bin_get_by_name(GST_BIN(pipeline_), "src");
    if (!old) return false;
    GstElementFactory* factory = gst_element_get_factory(old);
    const QByteArray element = factory ? QByteArray(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory))) : QByteArray("pipewiresrc");
    GstPad* pad = gst_element_get_static_pad(old, "src");
    GstPad* peer = pad ? gst_pad_get_peer(pad) : nullptr;
    if (!peer) { if (pad) gst_object_unref(pad); gst_object_unref(old); return false; }
    gst_pad_unlink(pad, peer);
    gst_object_unref(pad);
    gst_element_set_state(old, GST_STATE_NULL);
    gst_bin_remove(GST_BIN(pipeline_), old);
    gst_object_unref(old);
    // The same element and properties as at launch (pipewireSourceDescription).
    GstElement* fresh = gst_element_factory_make(element.constData(), "src");
    if (!fresh) { gst_object_unref(peer); return false; }
    const bool stamped = element != "pipewiresrc";
    gst_util_set_object_arg(G_OBJECT(fresh), "path", QByteArray::number(options_.pipewireNode).constData());
    gst_util_set_object_arg(G_OBJECT(fresh), "fd", QByteArray::number(pipewireFd).constData());
    gst_util_set_object_arg(G_OBJECT(fresh), "min-buffers", "1");
    gst_util_set_object_arg(G_OBJECT(fresh), "always-copy", "true");
    gst_util_set_object_arg(G_OBJECT(fresh), "keepalive-time", "1000");
    gst_util_set_object_arg(G_OBJECT(fresh), "resend-last", "true");
    if (!stamped) gst_util_set_object_arg(G_OBJECT(fresh), "do-timestamp", "true");
    gst_bin_add(GST_BIN(pipeline_), fresh);
    GstPad* freshPad = gst_element_get_static_pad(fresh, "src");
    const bool linked = freshPad && gst_pad_link(freshPad, peer) == GST_PAD_LINK_OK;
    if (freshPad) gst_object_unref(freshPad);
    gst_object_unref(peer);
    if (!linked) { gst_element_set_state(fresh, GST_STATE_NULL); gst_bin_remove(GST_BIN(pipeline_), fresh); return false; }
    attachSourceProbes(fresh, stamped, true);
    sourceLost_ = false;
    ++sourceReopens_;
    if (!gst_element_sync_state_with_parent(fresh)) return false;
    debugLog(QStringLiteral("source reopened on node %1 (%2 so far)").arg(options_.pipewireNode).arg(sourceReopens_));
    return true;
}
Error RecordingPipeline::pipewireUnreachable(const QStringList& attempts) {
    return {"recording_start_failed", putgd::strings::record::recording_pipeline::pipewire_isnt_running_so_the(), {{"reason", "pipewire_unreachable"}, {"attempts", QJsonArray::fromStringList(attempts)}}};
}
bool RecordingPipeline::relaunchFallback(bool dropGpu, bool dropUnthrottled) {
    // If an ambiguous error on an unthrottled GPU pipeline first tried GPU
    // throttled and that also failed before any frame, try CPU unthrottled
    // again before settling for CPU throttled.
    const bool restoreUnthrottled = dropGpu && droppedUnthrottledOnGpu_;
    if (restoreUnthrottled) droppedUnthrottledOnGpu_ = false;
    const bool keepUnthrottled = (unthrottled_ && !dropUnthrottled) || restoreUnthrottled;
    if (dropGpu) allowGpuConvert_ = false;
    pipewireUnreachable_ = false;
    tearDown();
    const auto options = options_;
    const QString audioEncoder = (options.audio || options.microphone) && !options.audioEncoders.isEmpty() ? options.audioEncoders.first() : QString();
    const QList<bool> gpuRequests = options.pipewireNode && keepUnthrottled ? QList<bool>{true, false} : QList<bool>{false};
    const QList<bool> cpuRequests = options.pipewireNode && (keepUnthrottled || droppedUnthrottledOnGpu_) ? QList<bool>{true, false} : QList<bool>{false};
    relaunchFailures_.clear();
    for (const auto& encoder : options.encoders) {
        const QString gpuConv = allowGpuConvert_ ? resolveGpuConverter(encoder) : QString();
        const QList<bool> converters = !gpuConv.isEmpty() ? QList<bool>{true, false} : QList<bool>{false};
        for (const bool useGpu : converters) {
            for (const bool unthrottled : (useGpu ? gpuRequests : cpuRequests)) {
                QString failure, element;
                if (launch(options, encoder, audioEncoder, unthrottled, useGpu ? gpuConv : QString(), failure, &element)) {
                    if (!useGpu) droppedUnthrottledOnGpu_ = false;
                    encoder_ = encoder;
                    audioEncoder_ = audioEncoder;
                    bus_.start();
                    return true;
                }
                debugLog("relaunch failed: " + failure);
                relaunchFailures_.append(failure);
                if (element == "pipewire") { pipewireUnreachable_ = true; return false; }
                if (element == "size_mismatch" || streamSizeMismatch_.load()) return false;
                if (useGpu && element == "vconv") break;
            }
        }
    }
    return false;
}
void RecordingPipeline::tearDown() {
    bus_.stop();
    unthrottled_ = false;
    gpuConvert_ = false;
    captureQueueProbe_.widened.store(false);
    captureQueueProbe_.applied.store(false);
    if (!pipeline_) { gst_clear_object(&captureQueueProbe_.queue); return; }
    // The capture thread pushes into appsrc; it stops before the pipeline does.
    if (options_.imageCopy) options_.imageCopy->stop();
    gst_element_set_state(pipeline_, GST_STATE_NULL);
    // Flushing in NULL ends any EOS send still waiting on a branch.
    for (auto& drain : drains_) if (drain.joinable()) drain.join();
    drains_.clear();
    gst_clear_object(&captureQueueProbe_.queue);
    gst_object_unref(pipeline_);
    pipeline_ = nullptr;
    gst_buffer_replace(&frameClock_.lastKept, nullptr);
    if (cropFollow_.changes || sourceReopens_) debugLog(QStringLiteral("window stream: crop changed %1 times, source reopened %2 times").arg(cropFollow_.changes).arg(sourceReopens_));
    cropFollow_ = {};
    microphone_.source = system_.source = nullptr;
    sourceLost_ = false;
    sourceReopens_ = 0;
    // Lateness: running time at the encoder minus the buffer's time; age: how
    // old a compositor frame time was when the frame reached the source pad.
    debugLog(QStringLiteral("timestamps: clock %1, video lateness %2, audio lateness %3, frame age %4, arrival-stamped frames %5, audio re-anchored %6 times")
                 .arg(clockName_, video_.lateness.text(), audio_.lateness.text(), frameClock_.age.text()).arg(frameClock_.arrival).arg(audio_.clock.corrections() + microphone_.clock.corrections() + system_.clock.corrections()));
    debugLog(QStringLiteral("frames: %1 reached the video encoder, %2 leaked at the capture queue; source arrivals %3 (interval %4), %5 with a repeated compositor time, contents %6 new / %7 same dropped, cadence lock %8 early dropped (%11 of them cursor-only frames) / %9 resyncs / %10 changes slotted after a repeat")
                 .arg(video_.passed.load()).arg(dropped_.load()).arg(frameClock_.interval.count + (frameClock_.lastArrival >= 0 ? 1 : 0)).arg(frameClock_.interval.text()).arg(frameClock_.repeatedPts).arg(frameClock_.distinctContents).arg(frameClock_.sameContents).arg(frameClock_.early).arg(frameClock_.resyncs).arg(frameClock_.afterRepeat).arg(frameClock_.ownHeld));
    if (clicks_.received()) debugLog(QStringLiteral("clicks: %1 received, rings drawn into %2 frames").arg(clicks_.received()).arg(clicks_.drawn()));
    if (!microphone_.drift.isEmpty()) debugLog("audio tap microphone (buffer:ms from contiguous@ms): " + microphone_.drift.join(' '));
    if (!system_.drift.isEmpty()) debugLog("audio tap system (buffer:ms from contiguous@ms): " + system_.drift.join(' '));
    if (repeatSkip_.skipped.load()) debugLog(QStringLiteral("repeats: %1 skipped before the encoder").arg(repeatSkip_.skipped.load()));
    stopping_ = false;
}
}
