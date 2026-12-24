#pragma once

#include <QPoint>
#include <QRect>
#include <QSize>
#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace putgd::record {

// KWin's RegionScreenCastSource allocates a framebuffer of QSize(qRound(w * s),
// qRound(h * s)) while RenderViewport projects the snapped global device rect
// [round(x * s), round((x + w) * s)) x [round(y * s), round((y + h) * s)) onto
// it. Whenever the snapped span differs from the texture size by 1 px, KWin
// bilinearly stretches or squeezes the entire frame (#2721).
//
// Requesting a slightly wider logical rectangle inside the output whose edges
// map to whole physical pixels (or, where pinned to a non-whole output edge,
// whose snapped span equals its texture size) eliminates KWin resampling, and
// FrameTap crops back to the exact physical pixels of the user's selection.
struct KdeRegionPlan {
    // True only when no non-resampling stream_region fits inside the output;
    // the caller streams that output directly and crops out `crop`.
    bool useOutput = false;
    // Global logical rectangle requested from KWin (equals outputLogical when useOutput).
    QRect streamLogical;
    // Expected physical pixel dimensions of the PipeWire stream frames.
    QSize streamSize;
    // Stream-relative physical pixel rectangle matching the user's selected
    // logical rectangle; empty when the stream already matches it exactly.
    QRect crop;
};

// Recovers KWin's configured output scale from wl_output's current mode (panel
// pixels before transform) and xdg_output's logical size. On fractional scales
// like 175% on 1920x1080 (logical 1097x617) or 1366x768 (logical 781x439), the
// raw ratio drifts from the true scale; snapping to Wayland's 1/120 grid when
// it reproduces both logical axes recovers KWin's exact scale.
inline double inferKdeOutputScale(const QSize& physicalMode, const QSize& logicalSize, bool turned) {
    if (physicalMode.isEmpty() || logicalSize.width() < 1 || logicalSize.height() < 1) return 1.0;
    const int physW = turned ? physicalMode.height() : physicalMode.width();
    const int physH = turned ? physicalMode.width() : physicalMode.height();
    if (physW < 1 || physH < 1) return 1.0;
    const double rawX = double(physW) / double(logicalSize.width());
    const double rawY = double(physH) / double(logicalSize.height());
    const int base = int(std::lround(0.5 * (rawX + rawY) * 120.0));
    bool found = false;
    bool bestFivePct = false;
    double bestErr = 0.0;
    double bestScale = 1.0;
    for (int dn = -2; dn <= 2; ++dn) {
        const int n = base + dn;
        if (n < 60 || n > 960) continue;
        const double s = double(n) / 120.0;
        if (std::lround(double(physW) / s) != logicalSize.width() ||
            std::lround(double(physH) / s) != logicalSize.height())
            continue;
        const bool fivePct = (n % 6) == 0;
        const double err = std::abs(double(physW) / s - double(logicalSize.width())) +
                           std::abs(double(physH) / s - double(logicalSize.height()));
        if (!found || (fivePct && !bestFivePct) || (fivePct == bestFivePct && err < bestErr)) {
            found = true;
            bestFivePct = fivePct;
            bestErr = err;
            bestScale = s;
        }
    }
    if (found) return bestScale;
    return rawX >= 0.5 && rawX <= 8.0 ? rawX : 1.0;
}

inline KdeRegionPlan planKdeRegion(const QRect& requested, const QRect& outputLogical, double scale,
                                   const QSize& outputPhysical = {}) {
    if (!requested.isValid() || !outputLogical.isValid() || !outputLogical.contains(requested) ||
        !(scale >= 0.5 && scale <= 8.0))
        return {false, requested, {}, {}};

    const auto dev = [scale](int v) { return int(std::lround(double(v) * scale)); };
    const auto tex = [scale](int len) { return int(std::lround(double(len) * scale)); };
    const auto isWhole = [scale](int v) {
        const double p = double(v) * scale;
        return std::abs(p - std::round(p)) < 1e-6;
    };

    const int reqL = dev(requested.x());
    const int reqR = dev(requested.x() + requested.width());
    const int reqT = dev(requested.y());
    const int reqB = dev(requested.y() + requested.height());
    const int reqW = reqR - reqL;
    const int reqH = reqB - reqT;
    if (reqW < 1 || reqH < 1) return {false, requested, {}, {}};

    const auto alignAxis = [&](int r0, int r1, int o0, int o1) -> std::optional<std::pair<int, int>> {
        if (isWhole(r0) && isWhole(r1) && dev(r1) - dev(r0) == tex(r1 - r0))
            return std::pair{r0, r1};
        const int loMin = std::max(o0, r0 - 120);
        const int hiMax = std::min(o1, r1 + 120);
        std::optional<int> w0, w1;
        for (int x = r0; x >= loMin; --x)
            if (isWhole(x)) { w0 = x; break; }
        for (int x = r1; x <= hiMax; ++x)
            if (isWhole(x)) { w1 = x; break; }
        if (w0 && w1 && dev(*w1) - dev(*w0) == tex(*w1 - *w0))
            return std::pair{*w0, *w1};

        for (const int pad : {8, 24, 120}) {
            const int a0 = std::max(o0, r0 - pad);
            const int b1 = std::min(o1, r1 + pad);
            bool found = false;
            int bestWhole = -1, bestExp = 0, bestS0 = r0, bestS1 = r1;
            for (int s0 = r0; s0 >= a0; --s0) {
                const int d0 = dev(s0);
                const int wh0 = isWhole(s0) ? 1 : 0;
                for (int s1 = r1; s1 <= b1; ++s1) {
                    if (dev(s1) - d0 != tex(s1 - s0)) continue;
                    const int whole = wh0 + (isWhole(s1) ? 1 : 0);
                    const int exp = (r0 - s0) + (s1 - r1);
                    if (!found || whole > bestWhole || (whole == bestWhole && exp < bestExp)) {
                        found = true;
                        bestWhole = whole;
                        bestExp = exp;
                        bestS0 = s0;
                        bestS1 = s1;
                    }
                }
            }
            if (found) return std::pair{bestS0, bestS1};
        }
        return std::nullopt;
    };

    const auto ax = alignAxis(requested.x(), requested.x() + requested.width(),
                              outputLogical.x(), outputLogical.x() + outputLogical.width());
    const auto ay = alignAxis(requested.y(), requested.y() + requested.height(),
                              outputLogical.y(), outputLogical.y() + outputLogical.height());
    if (ax && ay) {
        const QRect streamLogical(ax->first, ay->first, ax->second - ax->first, ay->second - ay->first);
        const QSize streamSize(tex(streamLogical.width()), tex(streamLogical.height()));
        QRect crop(reqL - dev(ax->first), reqT - dev(ay->first), reqW, reqH);
        if (crop == QRect(QPoint(0, 0), streamSize)) crop = {};
        return {false, streamLogical, streamSize, crop};
    }

    const QSize outPhys = !outputPhysical.isEmpty()
        ? outputPhysical
        : QSize(tex(outputLogical.width()), tex(outputLogical.height()));
    QRect crop = QRect(reqL - dev(outputLogical.x()), reqT - dev(outputLogical.y()), reqW, reqH)
                     .intersected(QRect(QPoint(0, 0), outPhys));
    if (!crop.isValid()) return {false, requested, {}, {}};
    if (crop == QRect(QPoint(0, 0), outPhys)) crop = {};
    return {true, outputLogical, outPhys, crop};
}

struct KdeOutputInfo {
    QRect logical;
    QSize physical;  // panel mode after transform
    double scale = 1.0;
};

struct KdeSelectedRegionPlan {
    int outputIndex = -1;
    double scale = 1.0;
    KdeRegionPlan plan;
};

// Mirrors KWin's ScreencastManager::devicePixelRatioForRegion: starts at 1.0
// and takes the maximum scale across every output intersecting `region`.
inline double kdeRegionKwinScale(const QRect& region, const std::vector<KdeOutputInfo>& outputs) {
    double scale = 1.0;
    for (const auto& o : outputs)
        if (o.logical.intersects(region)) scale = std::max(scale, o.scale);
    return scale;
}

// Selects an output containing `requested` and plans a non-resampling stream
// for it. When `kwinChoosesScale` is true (zkde_screencast_unstable_v1 v5+,
// scale == 0), KWin picks kdeRegionKwinScale(streamLogical, outputs): if the
// output is scaled below 1.0 or an intersecting output has a higher scale than
// the chosen output, returns std::nullopt so the caller falls back to an
// uncropped stream rather than cropping against a mismatched scale.
inline std::optional<KdeSelectedRegionPlan> planKdeRegionForOutputs(const QRect& requested,
                                                                    const std::vector<KdeOutputInfo>& outputs,
                                                                    bool kwinChoosesScale) {
    int chosen = -1;
    for (int i = 0; i < int(outputs.size()); ++i) {
        const auto& o = outputs[size_t(i)];
        if (!o.logical.isValid() || o.physical.isEmpty() || !o.logical.contains(requested)) continue;
        if (chosen < 0 || o.scale > outputs[size_t(chosen)].scale) chosen = i;
    }
    if (chosen < 0) return std::nullopt;
    const auto& out = outputs[size_t(chosen)];
    if (kwinChoosesScale) {
        if (out.scale < 1.0 - 1e-6) return std::nullopt;
        if (std::abs(kdeRegionKwinScale(requested, outputs) - out.scale) > 1e-6) return std::nullopt;
    }
    const KdeRegionPlan plan = planKdeRegion(requested, out.logical, out.scale, out.physical);
    if (kwinChoosesScale && !plan.useOutput &&
        std::abs(kdeRegionKwinScale(plan.streamLogical, outputs) - out.scale) > 1e-6)
        return std::nullopt;
    return KdeSelectedRegionPlan{chosen, out.scale, plan};
}

struct KdeOutputStreamPlan {
    // True when `stream_region` covering the output's full logical rectangle
    // produces exact, uncropped physical pixels matching the output's mode
    // without KWin resampling or scale mismatch (#3745). False means the
    // caller falls back to `stream_output` (with throttled max_framerate).
    bool useRegion = false;
    double scale = 1.0;
    QSize streamSize;
};

// Decides whether a whole-monitor capture of `outputs[outputIndex]` can use
// KWin's `stream_region` instead of `stream_output` (#3745). Requires an
// exact, non-resampling, uncropped physical-pixel match so scaled and rotated
// monitors keep exact panel pixel geometry (#3518) and never pick up another
// intersecting output's higher scale.
inline KdeOutputStreamPlan planKdeOutputStream(int outputIndex,
                                               const std::vector<KdeOutputInfo>& outputs,
                                               bool kwinChoosesScale) {
    if (outputIndex < 0 || size_t(outputIndex) >= outputs.size()) return {};
    const auto& out = outputs[size_t(outputIndex)];
    if (!out.logical.isValid() || out.physical.isEmpty() || !(out.scale >= 0.5 && out.scale <= 8.0))
        return {false, out.scale, out.physical};
    if (kwinChoosesScale) {
        if (out.scale < 1.0 - 1e-6) return {false, out.scale, out.physical};
        if (std::abs(kdeRegionKwinScale(out.logical, outputs) - out.scale) > 1e-6)
            return {false, out.scale, out.physical};
    }
    const KdeRegionPlan plan = planKdeRegion(out.logical, out.logical, out.scale, out.physical);
    if (plan.useOutput || plan.streamLogical != out.logical || !plan.crop.isEmpty() ||
        plan.streamSize != out.physical)
        return {false, out.scale, out.physical};
    return {true, out.scale, plan.streamSize};
}

// Physical pixel size of a KWin output stream (`stream_output`): the output's
// current wl_output mode, transposed when rotated 90 or 270 degrees. Empty when
// no usable mode (>= 2 px on each axis) was reported.
inline QSize kdeOutputPhysicalSize(const QSize& mode, bool turned) {
    if (mode.width() < 2 || mode.height() < 2) return {};
    return turned ? mode.transposed() : mode;
}

// Infers the scale of the KWin output hosting a window at `logical` from
// wl_output's physical mode and xdg_output's logical size (#3525). Prefers
// outputs containing the window's center (picking the highest scale when
// mirrored outputs overlap), then the largest-overlap output (breaking ties by
// highest scale). Returns 0.0 when no output with a usable physical mode
// intersects the window so the caller falls back to QScreen::devicePixelRatio.
inline double kdeWindowOutputScale(const QRect& logical, const std::vector<KdeOutputInfo>& outputs) {
    if (!logical.isValid() || outputs.empty()) return 0.0;
    const QPoint center = logical.center();
    double centerScale = 0.0;
    for (const auto& o : outputs) {
        if (!o.logical.isValid() || o.physical.isEmpty() || !(o.scale > 0.0)) continue;
        if (o.logical.contains(center)) centerScale = std::max(centerScale, o.scale);
    }
    if (centerScale > 0.0) return centerScale;
    qint64 bestArea = 0;
    double bestScale = 0.0;
    for (const auto& o : outputs) {
        if (!o.logical.isValid() || o.physical.isEmpty() || !(o.scale > 0.0)) continue;
        const QRect inter = o.logical.intersected(logical);
        if (!inter.isValid()) continue;
        const qint64 area = qint64(inter.width()) * qint64(inter.height());
        if (area > bestArea || (area == bestArea && o.scale > bestScale)) {
            bestArea = area;
            bestScale = o.scale;
        }
    }
    return bestScale;
}

// Physical size KWin's RegionScreenCastSource allocates for an unaligned
// fallback stream_region of `logical` at `scale` (spanning outputs, sub-100%
// on v5+, or overlapping higher-scale outputs).
inline QSize kdeFallbackRegionSize(const QRect& logical, double scale) {
    if (!logical.isValid() || !(scale > 0.0)) return {};
    return QSize(int(std::lround(double(logical.width()) * scale)),
                 int(std::lround(double(logical.height()) * scale)));
}

struct KdeRecordingGeometry {
    // Physical size of the PipeWire stream frames (for videocrop right/bottom margins).
    QSize streamSize;
    // Stream-relative physical crop for videocrop; empty when streamSize already
    // equals `canvas` (no alignment expansion and already even).
    QRect crop;
    // Encoded output canvas in physical pixels (always even width and height, >= 2).
    QSize canvas;
};

// Computes the encoder-safe (even-sized) physical crop and canvas for a KWin
// stream whose frames arrive at `streamSize` with desired stream-relative
// physical rectangle `requestedCrop` (empty means the full stream).
inline KdeRecordingGeometry kdeEvenRecordingGeometry(const QSize& streamSize, const QRect& requestedCrop) {
    if (streamSize.width() < 2 || streamSize.height() < 2) return {};
    const QRect full(QPoint(0, 0), streamSize);
    QRect target = requestedCrop.isValid() ? requestedCrop.intersected(full) : full;
    target.setWidth(target.width() & ~1);
    target.setHeight(target.height() & ~1);
    if (target.width() < 2 || target.height() < 2) return {};
    const QRect crop = target == full ? QRect{} : target;
    return {streamSize, crop, target.size()};
}

} // namespace putgd::record
