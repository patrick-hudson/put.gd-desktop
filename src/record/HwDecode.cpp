#include "HwDecode.h"
#include "DebugLog.h"
#include "VaapiFrames.h"
#include <QMutex>
#include <QMutexLocker>
#include <dlfcn.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}
#include "putgd/strings/record.h"

namespace putgd::record {
namespace {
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

VideoDecoder::VideoDecoder() = default;
VideoDecoder::~VideoDecoder() { close(); }

void VideoDecoder::close() {
    if (codec_) avcodec_free_context(&codec_);
    formatState_ = {int(AV_PIX_FMT_NONE), false};
    hardwareActive_ = false;
    simulated_ = false;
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
            for (const QString& node : vaapiRenderNodes()) {
                candidates_.push_back({int(AV_HWDEVICE_TYPE_VAAPI), node, false});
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
    // growth on VA-API/NVDEC; two extra surfaces let decodeTo keep the latest
    // frame referenced while decoding the next one in a GOP.
    ctx->thread_count = 1;
    ctx->extra_hw_frames = 2;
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

int VideoDecoder::transferToSoftware(AVFrame* frame) {
    if (!frame) return AVERROR(EINVAL);
    if (!frame->hw_frames_ctx) {
        if (simulated_) {
            ++hwFrames_;
            if (hooks_.failHardwareAt > 0 && hwFrames_ >= hooks_.failHardwareAt) return AVERROR(EIO);
        }
        return 0;
    }
    ++hwFrames_;
    if (hooks_.failHardwareAt > 0 && hwFrames_ >= hooks_.failHardwareAt) return AVERROR(EIO);
    AVFrame* sw = av_frame_alloc();
    if (!sw) return AVERROR(ENOMEM);
    int rc = av_hwframe_transfer_data(sw, frame, 0);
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
    return 0;
}

}  // namespace putgd::record
