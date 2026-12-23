#pragma once
#include <QImage>
#include <QSize>

struct AVFrame;
struct SwsContext;

namespace putgd::record {

enum class ScaleFilter { Point, Bilinear, Area };

// Converts decoded software AVFrames to QImage::Format_RGB32 via libswscale,
// applying the frame's YUV colorspace matrix (BT.709, BT.601, BT.2020, etc.)
// and color range (limited vs full / YUVJ*) through sws_setColorspaceDetails.
// Untagged frames keep libswscale's BT.601 default (matching libavfilter and
// put.gd's exported MP4/WebM files). The SwsContext and padded BGRA output
// buffer are reused across frames while geometry, pixel format, filter, matrix
// and range stay unchanged, avoiding per-frame table rebuilds.
class FrameScaler {
public:
    FrameScaler() = default;
    ~FrameScaler();
    FrameScaler(const FrameScaler&) = delete;
    FrameScaler& operator=(const FrameScaler&) = delete;

    void reset();

    // Scales and converts `source` to `targetSize` in `out`.
    // Returns false on invalid input, allocation failure, or scaler failure.
    bool scale(const AVFrame* source, const QSize& targetSize, ScaleFilter filter, QImage& out);

private:
    SwsContext* context_ = nullptr;
    AVFrame* buffer_ = nullptr;
    int srcWidth_ = 0;
    int srcHeight_ = 0;
    int srcFormat_ = -1;  // AVPixelFormat (-1 == AV_PIX_FMT_NONE)
    int dstWidth_ = 0;
    int dstHeight_ = 0;
    ScaleFilter filter_ = ScaleFilter::Bilinear;
    int colorspace_ = -1;
    int defaultSrcRange_ = 0;
    int srcRange_ = -1;
};

}  // namespace putgd::record
