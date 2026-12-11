#include "HwDecode.h"
#include "DebugLog.h"
#include "VaapiFrames.h"
#include <QMutex>
#include <QMutexLocker>
#include <algorithm>
#include <chrono>
#include <dlfcn.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}
#include "putgd/strings/record.h"

namespace putgd::record {
namespace {
constexpr int kSpeedSampleCount = 3;
// A hardware transfer slower than 14 ms cannot sustain 60 Hz preview scrubbing
// or 60 fps playback without lagging behind multi-threaded software decode.
constexpr double kMaxHardwareTransferMs = 14.0;
// When GPU-side downscaling is unavailable (e.g. an older iGPU lacking VPP)
// and a single full-resolution readback already exceeds 25 ms, switch right
// away instead of dropping startup frames waiting for more samples.
constexpr double kImmediateUnscaledTransferMs = 25.0;

QString avText(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof text);
    return QString::fromUtf8(text);
}

AVPixelFormat hwPixFmtFor(const AVCodec* decoder, AVHWDeviceType type) {
    if (!decoder || type == AV_HWDEVICE_TYPE_NONE) return AV_PIX_FMT_NONE;
    for (int i = 0;; ++i) {
        const AVCodecHWConfig* config = avcodec_get_hw_config(decoder, i);
        if (!config) return AV_PIX_FMT_NONE;
        if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && config->device_type == type)
            return config->pix_fmt;
    }
}

QString backendName(AVHWDeviceType type) {
    if (type == AV_HWDEVICE_TYPE_VAAPI) return QStringLiteral("vaapi");
    if (type == AV_HWDEVICE_TYPE_CUDA) return QStringLiteral("cuda");
    return QStringLiteral("software");
}

// Check driver libraries before calling av_hwdevice_ctx_create(CUDA) so
// machines without NVIDIA drivers skip CUDA without noise or delay.
bool cudaDecodeLibrariesPresent() {
    for (const char* library : {"libcuda.so.1", "libnvcuvid.so.1"}) {
        void* handle = dlopen(library, RTLD_LAZY | RTLD_LOCAL);
        if (!handle) return false;
        dlclose(handle);
    }
    return true;
}

AVPixelFormat chooseHardwareFormat(AVCodecContext* ctx, const AVPixelFormat* pixFmts) {
    auto* state = static_cast<HwFormatState*>(ctx->opaque);
    if (state && state->hwPixFmt != int(AV_PIX_FMT_NONE)) {
        for (const AVPixelFormat* p = pixFmts; *p != AV_PIX_FMT_NONE; ++p) {
            if (int(*p) == state->hwPixFmt) return *p;
        }
        state->rejected = true;
    }
    // Fail cleanly when the hardware pixel format is absent (unsupported
    // profile or failed hwaccel init) so VideoDecoder::fallback() immediately
    // reopens multi-threaded software decode instead of staying on 1 CPU thread.
    return AV_PIX_FMT_NONE;
}
}  // namespace

struct VideoDecoder::HwScaler {
    AVFilterGraph* graph = nullptr;
    AVFilterContext* src = nullptr;
    AVFilterContext* sink = nullptr;
    AVFrame* outFrame = nullptr;
    const void* framesCtxKey = nullptr;
    int inW = 0, inH = 0, inFmt = int(AV_PIX_FMT_NONE);
    int outW = 0, outH = 0;

    ~HwScaler() { reset(); }
    void reset() {
        if (outFrame) av_frame_free(&outFrame);
        if (graph) avfilter_graph_free(&graph);
        src = sink = nullptr;
        framesCtxKey = nullptr;
        inW = inH = outW = outH = 0;
        inFmt = int(AV_PIX_FMT_NONE);
    }
    bool matches(const AVFrame* frame, int w, int h) const {
        return graph && src && sink && frame->hw_frames_ctx
            && framesCtxKey == frame->hw_frames_ctx->data
            && inW == frame->width && inH == frame->height && inFmt == frame->format
            && outW == w && outH == h;
    }
    bool configure(AVCodecContext* codec, const QString& backend, const AVFrame* frame, int w, int h) {
        reset();
        if (!codec || !codec->hw_device_ctx || !frame || !frame->hw_frames_ctx) return false;
        const char* filterName = backend == QLatin1String("vaapi") ? "scale_vaapi"
                               : backend == QLatin1String("cuda")  ? "scale_cuda"
                                                                   : nullptr;
        if (!filterName) return false;
        const AVFilter* bufSrc = avfilter_get_by_name("buffer");
        const AVFilter* scaleFilter = avfilter_get_by_name(filterName);
        const AVFilter* bufSink = avfilter_get_by_name("buffersink");
        if (!bufSrc || !scaleFilter || !bufSink) return false;

        graph = avfilter_graph_alloc();
        if (!graph) return false;
        graph->nb_threads = 1;

        src = avfilter_graph_alloc_filter(graph, bufSrc, "in");
        if (!src) { reset(); return false; }
        AVBufferSrcParameters* params = av_buffersrc_parameters_alloc();
        if (!params) { reset(); return false; }
        params->format = frame->format;
        params->width = frame->width;
        params->height = frame->height;
        params->time_base = AVRational{1, 1000000};
        params->sample_aspect_ratio = AVRational{1, 1};
        params->hw_frames_ctx = frame->hw_frames_ctx;
#if LIBAVFILTER_VERSION_INT >= AV_VERSION_INT(10, 0, 0)
        params->color_space = frame->colorspace;
        params->color_range = frame->color_range;
#endif
        int rc = av_buffersrc_parameters_set(src, params);
        av_free(params);
        if (rc < 0 || avfilter_init_str(src, nullptr) < 0) { reset(); return false; }

        AVFilterContext* scaleCtx = avfilter_graph_alloc_filter(graph, scaleFilter, "scale");
        if (!scaleCtx) { reset(); return false; }
        scaleCtx->hw_device_ctx = av_buffer_ref(codec->hw_device_ctx);
        if (!scaleCtx->hw_device_ctx) { reset(); return false; }
        const QByteArray args = backend == QLatin1String("vaapi")
            ? QStringLiteral("w=%1:h=%2:format=nv12").arg(w).arg(h).toUtf8()
            : QStringLiteral("w=%1:h=%2").arg(w).arg(h).toUtf8();
        if (avfilter_init_str(scaleCtx, args.constData()) < 0) { reset(); return false; }

        if (avfilter_graph_create_filter(&sink, bufSink, "out", nullptr, nullptr, graph) < 0) { reset(); return false; }
        if (avfilter_link(src, 0, scaleCtx, 0) < 0 || avfilter_link(scaleCtx, 0, sink, 0) < 0) { reset(); return false; }
        if (avfilter_graph_config(graph, nullptr) < 0) { reset(); return false; }

        outFrame = av_frame_alloc();
        if (!outFrame) { reset(); return false; }
        framesCtxKey = frame->hw_frames_ctx->data;
        inW = frame->width;
        inH = frame->height;
        inFmt = frame->format;
        outW = w;
        outH = h;
        return true;
    }
    AVFrame* scale(AVFrame* frame) {
        if (!graph || !src || !sink || !outFrame) return nullptr;
        av_frame_unref(outFrame);
        if (av_buffersrc_add_frame_flags(src, frame, AV_BUFFERSRC_FLAG_KEEP_REF | AV_BUFFERSRC_FLAG_PUSH) < 0)
            return nullptr;
        if (av_buffersink_get_frame(sink, outFrame) < 0) {
            av_frame_unref(outFrame);
            return nullptr;
        }
        return outFrame;
    }
};

VideoDecoder::VideoDecoder() = default;
VideoDecoder::~VideoDecoder() { close(); }

void VideoDecoder::close() {
    scaler_.reset();
    gpuScaleUnavailable_ = false;
    if (codec_) avcodec_free_context(&codec_);
    formatState_ = {int(AV_PIX_FMT_NONE), false};
    hardwareActive_ = false;
    simulated_ = false;
    hardwareTooSlow_ = false;
    transferSamplesMs_.clear();
    label_.clear();
    backend_.clear();
}

QStringList VideoDecoder::supportedHardwareTypes(const AVCodec* decoder) {
    QStringList types;
    if (!decoder) return types;
    for (const AVHWDeviceType type : {AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_CUDA}) {
        if (hwPixFmtFor(decoder, type) != AV_PIX_FMT_NONE) types.append(backendName(type));
    }
    return types;
}

QString VideoDecoder::open(const AVStream* track, const HwDecodeHooks& hooks) {
    close();
    hooks_ = hooks;
    hwFrames_ = 0;
    candidates_.clear();
    candidateIndex_ = 0;
    if (!track || !track->codecpar) return putgd::strings::record::filmstrip::cannot_decode_the_working_clip();
    const AVCodec* decoder = avcodec_find_decoder(track->codecpar->codec_id);
    if (!decoder) return putgd::strings::record::filmstrip::cannot_decode_the_working_clip();

    if (hooks_.mode == HwDecodeMode::Auto) {
        if (hwPixFmtFor(decoder, AV_HWDEVICE_TYPE_VAAPI) != AV_PIX_FMT_NONE) {
            if (isNvidiaVaapiDriverName(qEnvironmentVariable("LIBVA_DRIVER_NAME"))) {
                debugLog(QStringLiteral("hwdecode: skipping vaapi (LIBVA_DRIVER_NAME=nvidia)"));
            } else {
                for (const QString& node : vaapiRenderNodes()) {
                    candidates_.push_back({int(AV_HWDEVICE_TYPE_VAAPI), node, false});
                }
            }
        }
        if (hwPixFmtFor(decoder, AV_HWDEVICE_TYPE_CUDA) != AV_PIX_FMT_NONE) {
            candidates_.push_back({int(AV_HWDEVICE_TYPE_CUDA), {}, false});
        }
    } else if (hooks_.mode == HwDecodeMode::SimulatedHardware) {
        candidates_.push_back({int(AV_HWDEVICE_TYPE_NONE), {}, true});
    }
    candidates_.push_back({int(AV_HWDEVICE_TYPE_NONE), {}, false});

    if (!openFromCurrentCandidate(track))
        return putgd::strings::record::filmstrip::cannot_decode_the_working_clip();
    return {};
}

bool VideoDecoder::fallback(const AVStream* track, const char* step, int avRc) {
    const QString previous = label_;
    close();
    if (!track || !track->codecpar) return false;
    if (candidateIndex_ + 1 >= candidates_.size()) return false;
    ++candidateIndex_;
    debugLog(avRc < 0
        ? QStringLiteral("hwdecode: %1 failed at %2 (%3), trying fallback").arg(previous, QString::fromLatin1(step), avText(avRc))
        : QStringLiteral("hwdecode: %1 failed at %2, trying fallback").arg(previous, QString::fromLatin1(step)));
    return openFromCurrentCandidate(track);
}

bool VideoDecoder::openFromCurrentCandidate(const AVStream* track) {
    const AVCodec* decoder = avcodec_find_decoder(track->codecpar->codec_id);
    if (!decoder) return false;
    for (; candidateIndex_ < candidates_.size(); ++candidateIndex_) {
        const Candidate& c = candidates_[candidateIndex_];
        if (c.deviceType != int(AV_HWDEVICE_TYPE_NONE)) {
            if (tryOpenHardware(decoder, track, c)) return true;
            continue;
        }
        if (openSoftware(decoder, track, c.simulated)) return true;
    }
    return false;
}

bool VideoDecoder::tryOpenHardware(const AVCodec* decoder, const AVStream* track, const Candidate& candidate) {
    const auto type = AVHWDeviceType(candidate.deviceType);
    const QString name = backendName(type);
    const AVPixelFormat hwFmt = hwPixFmtFor(decoder, type);
    if (hwFmt == AV_PIX_FMT_NONE) {
        debugLog(QStringLiteral("hwdecode: skipping %1 (no hwaccel config)").arg(name));
        return false;
    }
    AVBufferRef* device = nullptr;
    {
        // Serialize driver initialization across review worker threads (filmstrip,
        // skimmer, playhead, playback) to avoid libva/Mesa first-init races.
        static QMutex openMutex;
        QMutexLocker lock(&openMutex);
        if (type == AV_HWDEVICE_TYPE_CUDA && !cudaDecodeLibrariesPresent()) {
            debugLog(QStringLiteral("hwdecode: skipping %1 (CUDA/NVDEC libraries not present)").arg(name));
            return false;
        }
        const QByteArray devBytes = candidate.device.toUtf8();
        const char* devPath = devBytes.isEmpty() ? nullptr : devBytes.constData();
        const int rc = av_hwdevice_ctx_create(&device, type, devPath, nullptr, 0);
        if (rc < 0 || !device) {
            if (device) av_buffer_unref(&device);
            debugLog(QStringLiteral("hwdecode: skipping %1 (device create failed on %2: %3)").arg(name, candidate.device.isEmpty() ? QStringLiteral("default") : candidate.device, avText(rc)));
            return false;
        }
    }
    AVCodecContext* ctx = avcodec_alloc_context3(decoder);
    if (!ctx || avcodec_parameters_to_context(ctx, track->codecpar) < 0) {
        if (ctx) avcodec_free_context(&ctx);
        av_buffer_unref(&device);
        debugLog(QStringLiteral("hwdecode: skipping %1 (cannot configure codec context)").arg(name));
        return false;
    }
    formatState_ = {int(hwFmt), false};
    ctx->opaque = &formatState_;
    ctx->get_format = &chooseHardwareFormat;
    ctx->hw_device_ctx = device;  // transfers ownership to ctx
    // Single CPU thread avoids frame-threading races and excess surface pool
    // growth on VA-API/NVDEC; extra surfaces cover decodeTo's pending frame,
    // GPU downscale input references, and rapid seek/flush cycles.
    ctx->thread_count = 1;
    ctx->extra_hw_frames = 6;
    const int rc = avcodec_open2(ctx, decoder, nullptr);
    if (rc < 0) {
        avcodec_free_context(&ctx);
        formatState_ = {int(AV_PIX_FMT_NONE), false};
        debugLog(QStringLiteral("hwdecode: skipping %1 (avcodec_open2 failed: %2)").arg(name, avText(rc)));
        return false;
    }
    codec_ = ctx;
    hardwareActive_ = true;
    simulated_ = false;
    backend_ = name;
    label_ = QStringLiteral("%1/%2").arg(QString::fromUtf8(decoder->name), backend_);
    debugLog(QStringLiteral("hwdecode: opened %1 (%2)").arg(label_, candidate.device.isEmpty() ? QStringLiteral("default") : candidate.device));
    return true;
}

bool VideoDecoder::openSoftware(const AVCodec* decoder, const AVStream* track, bool simulated) {
    AVCodecContext* ctx = avcodec_alloc_context3(decoder);
    if (!ctx || avcodec_parameters_to_context(ctx, track->codecpar) < 0) {
        if (ctx) avcodec_free_context(&ctx);
        return false;
    }
    ctx->thread_count = 0;
    ctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    if (avcodec_open2(ctx, decoder, nullptr) < 0) {
        avcodec_free_context(&ctx);
        return false;
    }
    codec_ = ctx;
    formatState_ = {int(AV_PIX_FMT_NONE), false};
    hardwareActive_ = simulated;
    simulated_ = simulated;
    backend_ = simulated ? QStringLiteral("simulated") : QStringLiteral("software");
    label_ = QStringLiteral("%1/%2").arg(QString::fromUtf8(decoder->name), backend_);
    debugLog(QStringLiteral("hwdecode: opened %1").arg(label_));
    return true;
}

void VideoDecoder::recordTransferSample(double ms) {
    if (!hardwareActive_ || hardwareTooSlow_ || transferSamplesMs_.size() >= size_t(kSpeedSampleCount)) return;
    transferSamplesMs_.push_back(ms);
    if (gpuScaleUnavailable_ && ms > kImmediateUnscaledTransferMs) {
        hardwareTooSlow_ = true;
        debugLog(QStringLiteral("hwdecode: %1 unscaled transfer too slow (%2 ms), falling back to software")
            .arg(label_)
            .arg(ms, 0, 'f', 1));
        return;
    }
    if (transferSamplesMs_.size() < size_t(kSpeedSampleCount)) return;
    auto sorted = transferSamplesMs_;
    std::sort(sorted.begin(), sorted.end());
    const double medianMs = sorted[sorted.size() / 2];
    if (medianMs > kMaxHardwareTransferMs) {
        hardwareTooSlow_ = true;
        debugLog(QStringLiteral("hwdecode: %1 transfer too slow (%2 ms median over %3 frames), falling back to software")
            .arg(label_)
            .arg(medianMs, 0, 'f', 1)
            .arg(int(sorted.size())));
    }
}

int VideoDecoder::transferToSoftware(AVFrame* frame, const QSize& targetSize, bool sampleSpeed) {
    if (!frame) return AVERROR(EINVAL);
    if (!frame->hw_frames_ctx) {
        if (simulated_) {
            ++hwFrames_;
            if (hooks_.failHardwareAt > 0 && hwFrames_ >= hooks_.failHardwareAt) return AVERROR(EIO);
            if (sampleSpeed && hooks_.simulatedTransferMs > 0) recordTransferSample(double(hooks_.simulatedTransferMs));
        }
        return 0;
    }
    ++hwFrames_;
    if (hooks_.failHardwareAt > 0 && hwFrames_ >= hooks_.failHardwareAt) return AVERROR(EIO);

    const auto started = std::chrono::steady_clock::now();
    AVFrame* source = frame;
    if (!gpuScaleUnavailable_ && targetSize.isValid() && targetSize.width() >= 2 && targetSize.height() >= 2
        && frame->width > 0 && frame->height > 0) {
        const int outW = std::min(frame->width, std::max(2, (targetSize.width() + 1) & ~1));
        const int outH = std::min(frame->height, std::max(2, (targetSize.height() + 1) & ~1));
        if (outW < frame->width || outH < frame->height) {
            if (!scaler_) scaler_ = std::make_unique<HwScaler>();
            if (!scaler_->matches(frame, outW, outH)) {
                if (!scaler_->configure(codec_, backend_, frame, outW, outH)) {
                    scaler_.reset();
                    gpuScaleUnavailable_ = true;
                    debugLog(QStringLiteral("hwdecode: gpu scale unavailable for %1, transferring full frame").arg(label_));
                }
            }
            if (scaler_) {
                if (AVFrame* scaled = scaler_->scale(frame)) {
                    source = scaled;
                } else {
                    scaler_.reset();
                    gpuScaleUnavailable_ = true;
                    debugLog(QStringLiteral("hwdecode: gpu scale failed for %1, transferring full frame").arg(label_));
                }
            }
        }
    }

    AVFrame* sw = av_frame_alloc();
    if (!sw) {
        if (scaler_ && scaler_->outFrame) av_frame_unref(scaler_->outFrame);
        return AVERROR(ENOMEM);
    }
    int rc = av_hwframe_transfer_data(sw, source, 0);
    if (scaler_ && scaler_->outFrame) av_frame_unref(scaler_->outFrame);
    if (rc >= 0) rc = av_frame_copy_props(sw, frame);
    if (rc >= 0) {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(AVPixelFormat(sw->format));
        if (!desc || (desc->flags & AV_PIX_FMT_FLAG_HWACCEL) || !sw->data[0]) rc = AVERROR(EINVAL);
    }
    if (rc < 0) {
        av_frame_free(&sw);
        return rc;
    }
    av_frame_unref(frame);
    av_frame_move_ref(frame, sw);
    av_frame_free(&sw);
    if (sampleSpeed) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        recordTransferSample(ms);
    }
    return 0;
}

}  // namespace putgd::record
