#include "FrameScaler.h"
#include <cstring>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace putgd::record {
namespace {

int swsFlagsFor(ScaleFilter filter) {
    switch (filter) {
    case ScaleFilter::Point: return SWS_POINT;
    case ScaleFilter::Bilinear: return SWS_BILINEAR;
    case ScaleFilter::Area: return SWS_AREA;
    }
    return SWS_BILINEAR;
}

int swsColorspaceFor(AVColorSpace space) {
    switch (space) {
    case AVCOL_SPC_BT709: return SWS_CS_ITU709;
    case AVCOL_SPC_FCC: return SWS_CS_FCC;
    case AVCOL_SPC_BT470BG: return SWS_CS_ITU601;
    case AVCOL_SPC_SMPTE170M: return SWS_CS_SMPTE170M;
    case AVCOL_SPC_SMPTE240M: return SWS_CS_SMPTE240M;
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL: return SWS_CS_BT2020;
    default: return SWS_CS_DEFAULT;
    }
}

AVPixelFormat normalizedPixelFormat(AVPixelFormat format, bool& isJpegFormat) {
    isJpegFormat = true;
    switch (format) {
    case AV_PIX_FMT_YUVJ420P: return AV_PIX_FMT_YUV420P;
    case AV_PIX_FMT_YUVJ422P: return AV_PIX_FMT_YUV422P;
    case AV_PIX_FMT_YUVJ444P: return AV_PIX_FMT_YUV444P;
    case AV_PIX_FMT_YUVJ440P: return AV_PIX_FMT_YUV440P;
    case AV_PIX_FMT_YUVJ411P: return AV_PIX_FMT_YUV411P;
    default:
        isJpegFormat = false;
        return format;
    }
}

// Returns 1 for full range, 0 for limited range, or -1 to keep libswscale's
// default for the pixel format (limited for YUV, full for grayscale).
int swsSourceRangeFor(const AVFrame* frame, bool isJpegFormat) {
    if (frame->color_range == AVCOL_RANGE_JPEG) return 1;
    if (frame->color_range == AVCOL_RANGE_MPEG) return 0;
    return isJpegFormat ? 1 : -1;
}

}  // namespace

FrameScaler::~FrameScaler() { reset(); }

void FrameScaler::reset() {
    if (context_) {
        sws_freeContext(context_);
        context_ = nullptr;
    }
    if (buffer_) av_frame_free(&buffer_);
    srcWidth_ = srcHeight_ = dstWidth_ = dstHeight_ = 0;
    srcFormat_ = int(AV_PIX_FMT_NONE);
    filter_ = ScaleFilter::Bilinear;
    colorspace_ = -1;
    defaultSrcRange_ = 0;
    srcRange_ = -1;
}

bool FrameScaler::scale(const AVFrame* source, const QSize& targetSize, ScaleFilter filter, QImage& out) {
    if (!source || !source->data[0] || source->width < 1 || source->height < 1
        || targetSize.width() < 1 || targetSize.height() < 1) {
        return false;
    }
    bool isJpegFormat = false;
    const AVPixelFormat srcFormat = normalizedPixelFormat(AVPixelFormat(source->format), isJpegFormat);
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(srcFormat);
    if (!desc || (desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) return false;

    const int srcW = source->width;
    const int srcH = source->height;
    const int dstW = targetSize.width();
    const int dstH = targetSize.height();
    const bool geometryChanged = !context_
        || srcWidth_ != srcW || srcHeight_ != srcH || srcFormat_ != int(srcFormat)
        || dstWidth_ != dstW || dstHeight_ != dstH || filter_ != filter;
    if (geometryChanged) {
        context_ = sws_getCachedContext(context_, srcW, srcH, srcFormat, dstW, dstH,
                                        AV_PIX_FMT_BGRA, swsFlagsFor(filter), nullptr, nullptr, nullptr);
        if (!context_) {
            srcWidth_ = srcHeight_ = dstWidth_ = dstHeight_ = 0;
            srcFormat_ = int(AV_PIX_FMT_NONE);
            colorspace_ = -1;
            defaultSrcRange_ = 0;
            srcRange_ = -1;
            return false;
        }
        srcWidth_ = srcW;
        srcHeight_ = srcH;
        srcFormat_ = int(srcFormat);
        dstWidth_ = dstW;
        dstHeight_ = dstH;
        filter_ = filter;
        defaultSrcRange_ = 0;
        int* invTable = nullptr;
        int* table = nullptr;
        int initSrcRange = 0, dstRange = 0, brightness = 0, contrast = 1 << 16, saturation = 1 << 16;
        if (sws_getColorspaceDetails(context_, &invTable, &initSrcRange, &table, &dstRange,
                                     &brightness, &contrast, &saturation) >= 0) {
            defaultSrcRange_ = initSrcRange;
        }
    }

    const bool needsColor = !(desc->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL));
    if (needsColor) {
        const int cs = swsColorspaceFor(source->colorspace);
        const int requestedRange = swsSourceRangeFor(source, isJpegFormat);
        const int range = requestedRange >= 0 ? requestedRange : defaultSrcRange_;
        if (geometryChanged || colorspace_ != cs || srcRange_ != range) {
            int* invTable = nullptr;
            int* table = nullptr;
            int oldSrcRange = 0, dstRange = 0, brightness = 0, contrast = 1 << 16, saturation = 1 << 16;
            if (sws_getColorspaceDetails(context_, &invTable, &oldSrcRange, &table, &dstRange,
                                         &brightness, &contrast, &saturation) >= 0) {
                sws_setColorspaceDetails(context_, sws_getCoefficients(cs), range,
                                         table ? table : sws_getCoefficients(SWS_CS_DEFAULT),
                                         dstRange, brightness, contrast, saturation);
            }
            colorspace_ = cs;
            srcRange_ = range;
        }
    } else {
        colorspace_ = -1;
        srcRange_ = -1;
    }

    // Scale into an FFmpeg-allocated frame with 64-byte alignment: libswscale's
    // SIMD paths write whole vectors, so a tightly sized buffer whose width is
    // not a multiple of 16 pixels would overrun on its last row.
    if (!buffer_ || buffer_->width != dstW || buffer_->height != dstH) {
        av_frame_free(&buffer_);
        buffer_ = av_frame_alloc();
        if (!buffer_) return false;
        buffer_->format = AV_PIX_FMT_BGRA;
        buffer_->width = dstW;
        buffer_->height = dstH;
        if (av_frame_get_buffer(buffer_, 64) < 0) {
            av_frame_free(&buffer_);
            return false;
        }
    }

    if (sws_scale(context_, source->data, source->linesize, 0, srcH, buffer_->data, buffer_->linesize) <= 0)
        return false;

    QImage image(dstW, dstH, QImage::Format_RGB32);
    if (image.isNull()) return false;
    for (int y = 0; y < dstH; ++y)
        std::memcpy(image.scanLine(y), buffer_->data[0] + qint64(y) * buffer_->linesize[0], size_t(dstW) * 4);
    out = std::move(image);
    return true;
}

}  // namespace putgd::record
