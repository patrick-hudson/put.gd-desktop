#pragma once
#include <QSize>
#include <QString>
#include <QStringList>
#include <memory>
#include <vector>

struct AVCodec;
struct AVCodecContext;
struct AVFrame;
struct AVStream;

namespace putgd::record {

// Policy for hardware video decode. Auto tries VA-API, then CUDA/NVDEC, then
// multi-threaded software. SimulatedHardware is test-only and exercises the
// mid-stream fallback-and-reseek path even on headless CI without a GPU.
enum class HwDecodeMode {
    Auto,
    SoftwareOnly,
    SimulatedHardware,
};

// Test hooks for verifying software parity and mid-stream fallback. Production
// code always uses the default values.
struct HwDecodeHooks {
    HwDecodeMode mode = HwDecodeMode::Auto;
    // When > 0, forces the Nth hardware frame transfer (1-based) to fail with
    // AVERROR(EIO), exercising mid-stream fallback without losing the frame.
    int failHardwareAt = 0;
    // When > 0 with SimulatedHardware, reports this transfer latency (ms) to
    // the slow-hardware guard without sleeping.
    int simulatedTransferMs = 0;
};

// Shared with FFmpeg's get_format callback via AVCodecContext::opaque.
struct HwFormatState {
    int hwPixFmt = -1;  // AVPixelFormat (-1 == AV_PIX_FMT_NONE)
    bool rejected = false;
};

// Manages one FFmpeg video decoder with GPU acceleration (VA-API first, then
// CUDA/NVDEC) and silent automatic fallback to multi-threaded software decode.
// Frames decoded on the GPU are optionally downscaled on the GPU (scale_vaapi
// or scale_cuda when available) and transferred to system memory on demand so
// the caller's scale and draw path stays unchanged.
class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();
    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    // Opens the first usable decoder for `track` (GPU first when Auto, then
    // multi-threaded software). Returns empty on success, or an error string.
    QString open(const AVStream* track, const HwDecodeHooks& hooks = {});

    // Closes the failed hardware decoder and opens the next candidate (another
    // GPU node/backend, or multi-threaded software). Returns true when a next
    // decoder opened, false when no fallback remains.
    bool fallback(const AVStream* track, const char* step, int avRc = 0);

    void close();

    AVCodecContext* context() const { return codec_; }
    bool usingHardware() const { return hardwareActive_; }
    bool hardwareRejected() const { return formatState_.rejected; }
    // True once measured short-burst hardware transfers exceeded the real-time
    // preview budget, signalling callers to switch to software without dropping
    // the frame already transferred.
    bool hardwareTooSlow() const { return hardwareTooSlow_; }
    // Diagnostic identifier: "<codec>/<backend>", e.g. "h264/vaapi",
    // "h264/cuda", "h264/software", or empty when closed.
    QString label() const { return label_; }
    // Backend alone: "vaapi", "cuda", "software", or empty when closed.
    QString backend() const { return backend_; }
    int hardwareFrames() const { return hwFrames_; }

    // Transfers `frame` to system memory in place when it is a GPU frame
    // (preserving timestamps and color properties). When `targetSize` is valid
    // and smaller than `frame`, tries GPU-side downscaling (scale_vaapi /
    // scale_cuda) before readback to avoid transferring full-resolution frames.
    // When `sampleSpeed` is true, measures the first few transfers and sets
    // `hardwareTooSlow()` if the median exceeds the 60 Hz frame budget.
    // Returns 0 on success or a negative AVERROR code on failure.
    int transferToSoftware(AVFrame* frame, const QSize& targetSize = {}, bool sampleSpeed = false);

    // Hardware decode backends compiled into FFmpeg for `decoder` (e.g.
    // ["vaapi", "cuda"]). Inspects static codec configs only; opens no device.
    static QStringList supportedHardwareTypes(const AVCodec* decoder);

private:
    struct Candidate {
        int deviceType = 0;  // AVHWDeviceType (0 == AV_HWDEVICE_TYPE_NONE)
        QString device;      // DRM render node path for VA-API, empty otherwise
        bool simulated = false;
    };
    struct HwScaler;

    bool openFromCurrentCandidate(const AVStream* track);
    bool tryOpenHardware(const AVCodec* decoder, const AVStream* track, const Candidate& candidate);
    bool openSoftware(const AVCodec* decoder, const AVStream* track, bool simulated);
    void recordTransferSample(double ms);

    AVCodecContext* codec_ = nullptr;
    std::unique_ptr<HwScaler> scaler_;
    bool gpuScaleUnavailable_ = false;
    HwFormatState formatState_;
    std::vector<Candidate> candidates_;
    size_t candidateIndex_ = 0;
    bool hardwareActive_ = false;
    bool simulated_ = false;
    bool hardwareTooSlow_ = false;
    std::vector<double> transferSamplesMs_;
    QString label_;
    QString backend_;
    int hwFrames_ = 0;
    HwDecodeHooks hooks_;
};

}  // namespace putgd::record
