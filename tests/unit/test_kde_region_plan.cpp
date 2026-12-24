#include "record/KdeRegionPlan.h"
#include <QTest>
#include <algorithm>
#include <cmath>

using putgd::record::KdeOutputInfo;
using putgd::record::KdeRecordingGeometry;
using putgd::record::KdeRegionPlan;
using putgd::record::inferKdeOutputScale;
using putgd::record::kdeEvenRecordingGeometry;
using putgd::record::kdeFallbackRegionSize;
using putgd::record::kdeRegionKwinScale;
using putgd::record::planKdeRegion;
using putgd::record::planKdeRegionForOutputs;

namespace {
int kwinRound(double v) { return int(std::lround(v)); }

// Mirrors KWin's RegionScreenCastSource + RenderViewport invariants and
// verifies that the cropped frame matches the selected region pixel-for-pixel
// with zero resampling and nothing outside the selection.
void verifyPlan(const QRect& requested, const QRect& outputLogical, double scale, const QSize& outputPhysical) {
    const KdeRegionPlan plan = planKdeRegion(requested, outputLogical, scale, outputPhysical);
    QVERIFY2(plan.streamLogical.isValid(), "streamLogical must be valid");
    QVERIFY2(outputLogical.contains(plan.streamLogical), "streamLogical must stay inside the output");
    QVERIFY2(plan.streamLogical.contains(requested), "streamLogical must cover the requested region");
    QVERIFY2(!plan.streamSize.isEmpty(), "streamSize must be non-empty");

    const int reqL = kwinRound(requested.x() * scale);
    const int reqR = kwinRound((requested.x() + requested.width()) * scale);
    const int reqT = kwinRound(requested.y() * scale);
    const int reqB = kwinRound((requested.y() + requested.height()) * scale);
    const int reqW = reqR - reqL;
    const int reqH = reqB - reqT;

    const QRect effCrop = plan.crop.isEmpty() ? QRect(QPoint(0, 0), plan.streamSize) : plan.crop;
    QVERIFY2(QRect(QPoint(0, 0), plan.streamSize).contains(effCrop), "crop must lie inside streamSize");

    if (!plan.useOutput) {
        const int sL = kwinRound(plan.streamLogical.x() * scale);
        const int sR = kwinRound((plan.streamLogical.x() + plan.streamLogical.width()) * scale);
        const int sT = kwinRound(plan.streamLogical.y() * scale);
        const int sB = kwinRound((plan.streamLogical.y() + plan.streamLogical.height()) * scale);
        const int texW = kwinRound(plan.streamLogical.width() * scale);
        const int texH = kwinRound(plan.streamLogical.height() * scale);
        QCOMPARE(sR - sL, texW);
        QCOMPARE(sB - sT, texH);
        QCOMPARE(plan.streamSize, QSize(texW, texH));
        // Cropped frame covers the exact physical pixels of `requested`, nothing outside.
        QCOMPARE(sL + effCrop.x(), reqL);
        QCOMPARE(sT + effCrop.y(), reqT);
        QCOMPARE(effCrop.width(), reqW);
        QCOMPARE(effCrop.height(), reqH);
    } else {
        QCOMPARE(plan.streamLogical, outputLogical);
        QCOMPARE(plan.streamSize, outputPhysical);
        const int oL = kwinRound(outputLogical.x() * scale);
        const int oT = kwinRound(outputLogical.y() * scale);
        const QRect expected = QRect(reqL - oL, reqT - oT, reqW, reqH).intersected(QRect(QPoint(0, 0), outputPhysical));
        QCOMPARE(effCrop, expected);
    }

    // Origin consistency: FrameTap crops before ScrollCapture::work sees frames,
    // so KdeFakeInput::setArea(requested, effCrop.size()), Gate::origin = requested.topLeft(),
    // watch holes and insideBar exclusion all share `requested` as origin rather than `streamLogical`.
    const double sx = double(effCrop.width()) / double(requested.width());
    const double sy = double(effCrop.height()) / double(requested.height());
    // Pointer at cropped frame pixel (0, 0) maps to requested.topLeft(), and
    // at (effCrop.width(), effCrop.height()) maps to requested.bottomRight() + (1, 1).
    const auto fakeInputLogical = [&](double px, double py) {
        return QPointF(requested.x() + px * double(requested.width()) / double(effCrop.width()),
                       requested.y() + py * double(requested.height()) / double(effCrop.height()));
    };
    const auto gateLogical = [&](double px, double py) {
        return QPointF(requested.x() + px / sx, requested.y() + py / sy);
    };
    for (const QPoint& pt : {QPoint(0, 0), QPoint(effCrop.width() / 2, effCrop.height() / 2),
                             QPoint(effCrop.width() - 1, effCrop.height() - 1)}) {
        const QPointF a = fakeInputLogical(pt.x(), pt.y());
        const QPointF b = gateLogical(pt.x(), pt.y());
        QVERIFY(std::abs(a.x() - b.x()) < 1e-9);
        QVERIFY(std::abs(a.y() - b.y()) < 1e-9);
        // Must agree with actual physical pixel center within 1 logical pixel (no streamLogical shift).
        const int globalPhysX = (plan.useOutput ? kwinRound(outputLogical.x() * scale)
                                                : kwinRound(plan.streamLogical.x() * scale)) +
                                effCrop.x() + pt.x();
        const int globalPhysY = (plan.useOutput ? kwinRound(outputLogical.y() * scale)
                                                : kwinRound(plan.streamLogical.y() * scale)) +
                                effCrop.y() + pt.y();
        QVERIFY2(std::abs(a.x() - globalPhysX / scale) <= 1.0,
                 qPrintable(QStringLiteral("pointer X drift %1 vs %2").arg(a.x()).arg(globalPhysX / scale)));
        QVERIFY2(std::abs(a.y() - globalPhysY / scale) <= 1.0,
                 qPrintable(QStringLiteral("pointer Y drift %1 vs %2").arg(a.y()).arg(globalPhysY / scale)));
    }
}
} // namespace

class KdeRegionPlanTest : public QObject {
    Q_OBJECT
private slots:
    void inferScaleRecoversExactFractionalScales() {
        const QList<QSize> modes{{1366, 768}, {1920, 1080}, {2560, 1440}, {3840, 2160}, {1080, 1920}};
        for (const QSize& mode : modes) {
            for (const bool turned : {false, true}) {
                const QSize phys = turned ? mode.transposed() : mode;
                for (const int pct : {100, 110, 115, 120, 125, 130, 140, 150, 160, 175, 200, 225, 250}) {
                    const double expected = double(pct) / 100.0;
                    const QSize logical(kwinRound(phys.width() / expected), kwinRound(phys.height() / expected));
                    const double inferred = inferKdeOutputScale(mode, logical, turned);
                    QVERIFY2(std::abs(inferred - expected) < 1e-9,
                             qPrintable(QStringLiteral("mode %1x%2 turned=%3 pct=%4 logical=%5x%6 got=%7")
                                            .arg(mode.width()).arg(mode.height()).arg(turned)
                                            .arg(pct).arg(logical.width()).arg(logical.height()).arg(inferred, 0, 'f', 6)));
                }
            }
        }
    }

    // #2721 exact failing case: 1000x680 Firefox content area at 125% on 1920x1080.
    void issue2721FirefoxAt125Percent() {
        const QRect output(0, 0, 1536, 864);
        const QRect requested(268, 138, 886, 514);
        const KdeRegionPlan plan = planKdeRegion(requested, output, 1.25, QSize(1920, 1080));
        QVERIFY(!plan.useOutput);
        QCOMPARE(plan.streamLogical, QRect(268, 136, 888, 516));
        QCOMPARE(plan.streamSize, QSize(1110, 645));
        QCOMPARE(plan.crop, QRect(0, 3, 1108, 642));
        verifyPlan(requested, output, 1.25, QSize(1920, 1080));
    }

    void integerScalesNeedNoExpansionOrCrop() {
        for (const double scale : {1.0, 2.0}) {
            const QSize phys(1920, 1080);
            const QRect output(0, 0, int(1920 / scale), int(1080 / scale));
            for (const QRect& r : {QRect(13, 17, 301, 203), QRect(0, 0, output.width(), output.height()),
                                   QRect(output.width() - 123, output.height() - 97, 123, 97)}) {
                const KdeRegionPlan plan = planKdeRegion(r, output, scale, phys);
                QVERIFY(!plan.useOutput);
                QCOMPARE(plan.streamLogical, r);
                QVERIFY(plan.crop.isEmpty());
                verifyPlan(r, output, scale, phys);
            }
        }
    }

    void allRequiredScalesPositionsAndSizes() {
        const QSize phys(1920, 1080);
        for (const int pct : {100, 125, 150, 175, 200}) {
            const double scale = double(pct) / 100.0;
            const QRect output(0, 0, kwinRound(phys.width() / scale), kwinRound(phys.height() / scale));
            // Sweep all residue classes modulo 4 for x, y, w, h in the interior.
            for (int dx = 0; dx < 4; ++dx)
                for (int dw = 0; dw < 4; ++dw)
                    for (int dy = 0; dy < 4; ++dy)
                        for (int dh = 0; dh < 4; ++dh)
                            verifyPlan(QRect(100 + dx, 80 + dy, 300 + dw, 200 + dh), output, scale, phys);
        }
    }

    void rightAndBottomScreenEdgesCannotGrowOutwards() {
        const QSize phys(1920, 1080);
        for (const int pct : {100, 125, 150, 175, 200}) {
            const double scale = double(pct) / 100.0;
            const QRect output(0, 0, kwinRound(phys.width() / scale), kwinRound(phys.height() / scale));
            for (int w : {64, 65, 66, 67, 100, 301, 514, output.width()}) {
                for (int h : {64, 65, 66, 67, 100, 203, 411, output.height()}) {
                    if (w > output.width() || h > output.height()) continue;
                    // Flush against right and bottom edges.
                    verifyPlan(QRect(output.width() - w, output.height() - h, w, h), output, scale, phys);
                    // 1..3 px inside right and bottom edges.
                    for (int inset : {1, 2, 3}) {
                        if (output.width() - w - inset >= 0 && output.height() - h - inset >= 0)
                            verifyPlan(QRect(output.width() - w - inset, output.height() - h - inset, w, h),
                                       output, scale, phys);
                    }
                    // Flush against top and left edges.
                    verifyPlan(QRect(0, 0, w, h), output, scale, phys);
                }
            }
        }
    }

    void secondMonitorWithAnotherScale() {
        struct Setup { QRect primary; double s1; QRect secondary; double s2; QSize phys2; };
        const QList<Setup> setups{
            // Primary 100% (1920x1080), secondary 125% on the right.
            {{0, 0, 1920, 1080}, 1.0, {1920, 0, 1536, 864}, 1.25, {1920, 1080}},
            // Primary 100%, secondary 150% on the right.
            {{0, 0, 1920, 1080}, 1.0, {1920, 0, 1280, 720}, 1.5, {1920, 1080}},
            // Primary 100%, secondary 175% on the right (non-multiple-of-4 logical size 1097x617).
            {{0, 0, 1920, 1080}, 1.0, {1920, 0, 1097, 617}, 1.75, {1920, 1080}},
            // Primary 175% (logical width 1097), secondary 125% on the right (odd origin 1097!).
            {{0, 0, 1097, 617}, 1.75, {1097, 0, 1536, 864}, 1.25, {1920, 1080}},
            // Primary 125% (logical height 864), secondary 175% below.
            {{0, 0, 1536, 864}, 1.25, {0, 864, 1097, 617}, 1.75, {1920, 1080}},
            // Secondary 150% to the LEFT of a 175% primary (negative odd origin -1097 -> fallback).
            {{183, 0, 1097, 617}, 1.75, {-1097, 0, 1280, 720}, 1.5, {1920, 1080}},
        };
        for (const Setup& s : setups) {
            const QRect& o = s.secondary;
            const QList<QRect> regions{
                // Interior across residue classes.
                QRect(o.x() + 101, o.y() + 82, 502, 314),
                QRect(o.x() + 103, o.y() + 83, 501, 315),
                // Touching the shared edge with the primary monitor.
                QRect(o.x(), o.y() + 50, 402, 302),
                // Touching right and bottom edges.
                QRect(o.x() + o.width() - 301, o.y() + o.height() - 203, 301, 203),
                // Entire secondary monitor.
                o,
            };
            for (const QRect& r : regions) {
                const KdeRegionPlan plan = planKdeRegion(r, o, s.s2, s.phys2);
                QVERIFY2(!plan.streamLogical.intersects(s.primary),
                         "streamLogical must never cross onto the adjacent monitor");
                verifyPlan(r, o, s.s2, s.phys2);
            }
        }
    }

    void insideBarExclusionMatchesCroppedFrameOrigin() {
        const QRect output(0, 0, 1536, 864);
        const QRect requested(268, 138, 886, 514);
        const KdeRegionPlan plan = planKdeRegion(requested, output, 1.25, QSize(1920, 1080));
        const int frameW = plan.crop.width();
        const int frameH = plan.crop.height();
        const double sx = double(frameW) / double(requested.width());
        const double sy = double(frameH) / double(requested.height());
        // A bar placed inside the bottom-right corner of `requested` (logical).
        const QRect insideBar(requested.x() + requested.width() - 220,
                              requested.y() + requested.height() - 52, 212, 44);
        const int margin = 6;
        const QRect bar = insideBar.adjusted(-margin, -margin, margin, margin).translated(-requested.topLeft());
        const int x0 = std::clamp(int(std::floor(bar.left() * sx)), 0, frameW);
        const int y0 = std::clamp(int(std::floor(bar.top() * sy)), 0, frameH);
        const int x1 = std::clamp(int(std::ceil((bar.right() + 1) * sx)), 0, frameW);
        const int y1 = std::clamp(int(std::ceil((bar.bottom() + 1) * sy)), 0, frameH);
        // Actual physical coordinates of `insideBar` inside the cropped frame:
        const int cropPhysL = kwinRound(requested.x() * 1.25);
        const int cropPhysT = kwinRound(requested.y() * 1.25);
        const int barPhysL = kwinRound(insideBar.x() * 1.25) - cropPhysL;
        const int barPhysT = kwinRound(insideBar.y() * 1.25) - cropPhysT;
        const int barPhysR = kwinRound((insideBar.x() + insideBar.width()) * 1.25) - cropPhysL;
        const int barPhysB = kwinRound((insideBar.y() + insideBar.height()) * 1.25) - cropPhysT;
        QVERIFY(x0 <= barPhysL);
        QVERIFY(y0 <= barPhysT);
        QVERIFY(x1 >= barPhysR);
        QVERIFY(y1 >= barPhysB);
        QVERIFY(x1 <= frameW);
        QVERIFY(y1 <= frameH);
    }

    // S1: KWin v5+ (scale == 0) picks max(1.0, max intersecting output scale).
    // Never align/crop against a different scale on sub-100% or overlapping mixed-scale outputs.
    void multiOutputAndSubUnitScaleRespectKwinSelection() {
        // 1. Sub-100% output (75%): KWin v5 streams at 1.0, not 0.75 -> skip crop plan on v5.
        {
            const std::vector<KdeOutputInfo> outs{{{0, 0, 2560, 1440}, {1920, 1080}, 0.75}};
            QVERIFY(!planKdeRegionForOutputs(QRect(100, 100, 400, 300), outs, true).has_value());
            // Before v5, put.gd passes the inferred scale explicitly, so planning is valid.
            QVERIFY(planKdeRegionForOutputs(QRect(100, 100, 400, 300), outs, false).has_value());
        }
        // 2. Mirrored outputs (100% projector + 150% laptop at same logical position, either order):
        // KWin v5 streams at max(1.0, 1.5) = 1.5, so we must pick the 150% output regardless of order.
        for (const bool projectorFirst : {true, false}) {
            const KdeOutputInfo laptop{{0, 0, 1280, 720}, {1920, 1080}, 1.5};
            const KdeOutputInfo proj{{0, 0, 1280, 720}, {1280, 720}, 1.0};
            const std::vector<KdeOutputInfo> outs = projectorFirst ? std::vector<KdeOutputInfo>{proj, laptop}
                                                                   : std::vector<KdeOutputInfo>{laptop, proj};
            const auto sel = planKdeRegionForOutputs(QRect(101, 81, 401, 301), outs, true);
            QVERIFY(sel.has_value());
            QCOMPARE(sel->outputIndex, projectorFirst ? 1 : 0);
            QCOMPARE(sel->scale, 1.5);
            QCOMPARE(sel->plan.streamSize, QSize(603, 453));
            QCOMPARE(sel->plan.crop, QRect(2, 2, 601, 451));
        }
        // 3. Partially overlapping outputs: 150% laptop [0,0,1280,720] overlaps 100% projector [0,0,1920,1080].
        // A region starting inside the laptop must not be planned at 1.0, and a region just to the right
        // of the laptop whose aligned expansion would intersect the laptop must fall back cleanly.
        {
            const std::vector<KdeOutputInfo> outs{
                {{0, 0, 1920, 1080}, {1920, 1080}, 1.0},
                {{0, 0, 1280, 720}, {1920, 1080}, 1.5},
            };
            // Inside both: picks 1.5.
            const auto both = planKdeRegionForOutputs(QRect(101, 81, 401, 301), outs, true);
            QVERIFY(both.has_value());
            QCOMPARE(both->scale, 1.5);
            // Straddling x=1280 on the 100% projector: intersects the 150% laptop -> KWin uses 1.5, not 1.0 -> fall back.
            const auto straddle = planKdeRegionForOutputs(QRect(1200, 100, 400, 300), outs, true);
            QVERIFY(!straddle.has_value());
            // Entirely to the right of the laptop ([1,0,1280,720] ends at x=1281) on a 125% output
            // whose leftward expansion to x=1280 crosses onto the 150% laptop -> fall back.
            const std::vector<KdeOutputInfo> outs125{
                {{0, 0, 1536, 864}, {1920, 1080}, 1.25},
                {{1, 0, 1280, 720}, {1920, 1080}, 1.5},
            };
            const auto encroaching = planKdeRegionForOutputs(QRect(1281, 100, 200, 200), outs125, true);
            QVERIFY(!encroaching.has_value());
        }
    }

    // #3455: KDE region recordings use physical pixels with even encoder dimensions,
    // exact monitor-cropped alignment, screen edges, 4K 200%, and mixed-scale monitors.
    void recordingEvenGeometryAtAllScalesEdgesAndMultiMonitor() {
        // 1. 125% exact aligned even region: [160, 80, 960, 560] -> 1200x700, no crop needed.
        {
            const std::vector<KdeOutputInfo> outs{{{0, 0, 1536, 864}, {1920, 1080}, 1.25}};
            const auto sel = planKdeRegionForOutputs(QRect(160, 80, 960, 560), outs, true);
            QVERIFY(sel.has_value());
            const KdeRecordingGeometry g = kdeEvenRecordingGeometry(sel->plan.streamSize, sel->plan.crop);
            QCOMPARE(g.streamSize, QSize(1200, 700));
            QVERIFY(g.crop.isEmpty());
            QCOMPARE(g.canvas, QSize(1200, 700));
        }
        // 2. 125% logical-even but physical-odd region: [100, 100, 100, 100] -> 125x125 -> cropped to even 124x124.
        {
            const std::vector<KdeOutputInfo> outs{{{0, 0, 1536, 864}, {1920, 1080}, 1.25}};
            const auto sel = planKdeRegionForOutputs(QRect(100, 100, 100, 100), outs, true);
            QVERIFY(sel.has_value());
            const KdeRecordingGeometry g = kdeEvenRecordingGeometry(sel->plan.streamSize, sel->plan.crop);
            QCOMPARE(g.streamSize, QSize(125, 125));
            QCOMPARE(g.crop, QRect(0, 0, 124, 124));
            QCOMPARE(g.canvas, QSize(124, 124));
        }
        // 3. 175% right/bottom screen edge: [796, 414, 301, 203] on 1920x1080 (logical 1097x617)
        // expands inward to 527x359, physical region is odd 527x355 -> even 526x354 with 0 outside pixels.
        {
            const std::vector<KdeOutputInfo> outs{{{0, 0, 1097, 617}, {1920, 1080}, 1.75}};
            const auto sel = planKdeRegionForOutputs(QRect(796, 414, 301, 203), outs, true);
            QVERIFY(sel.has_value());
            QVERIFY(!sel->plan.useOutput);
            const KdeRecordingGeometry g = kdeEvenRecordingGeometry(sel->plan.streamSize, sel->plan.crop);
            QCOMPARE(g.streamSize, QSize(527, 359));
            QCOMPARE(g.crop, QRect(0, 4, 526, 354));
            QCOMPARE(g.canvas, QSize(526, 354));
            QVERIFY(QRect(QPoint(0, 0), g.streamSize).contains(g.crop));
        }
        // 4. 4K 200% (3840x2160, logical 1920x1080): even and odd logical regions both map to exact even physical pixels.
        {
            const std::vector<KdeOutputInfo> outs{{{0, 0, 1920, 1080}, {3840, 2160}, 2.0}};
            for (const QRect& r : {QRect(60, 40, 1800, 1000), QRect(61, 41, 1801, 1001)}) {
                const auto sel = planKdeRegionForOutputs(r, outs, true);
                QVERIFY(sel.has_value());
                const KdeRecordingGeometry g = kdeEvenRecordingGeometry(sel->plan.streamSize, sel->plan.crop);
                QCOMPARE(g.canvas, QSize(r.width() * 2, r.height() * 2));
                QVERIFY(g.crop.isEmpty());
            }
        }
        // 5. Two monitors with different scales (100% + 150%):
        //    - region on 150% monitor stays on 150% monitor and produces even physical canvas
        //    - region spanning both monitors falls back to KWin's max intersecting scale (1.5) and crops odd axes to even
        {
            const std::vector<KdeOutputInfo> outs{
                {{0, 0, 1920, 1080}, {1920, 1080}, 1.0},
                {{1920, 0, 1280, 720}, {1920, 1080}, 1.5},
            };
            const auto onSecond = planKdeRegionForOutputs(QRect(2021, 81, 401, 301), outs, true);
            QVERIFY(onSecond.has_value());
            QCOMPARE(onSecond->outputIndex, 1);
            const KdeRecordingGeometry g2 = kdeEvenRecordingGeometry(onSecond->plan.streamSize, onSecond->plan.crop);
            QCOMPARE(g2.canvas, QSize(600, 450));
            QCOMPARE(g2.canvas.width() % 2, 0);
            QCOMPARE(g2.canvas.height() % 2, 0);
            QVERIFY(QRect(QPoint(0, 0), g2.streamSize).contains(g2.crop));

            const QRect spanning(1700, 200, 402, 302);
            QVERIFY(!planKdeRegionForOutputs(spanning, outs, true).has_value());
            QVERIFY(!planKdeRegionForOutputs(spanning, outs, false).has_value());
            const double kwinScale = kdeRegionKwinScale(spanning, outs);
            QCOMPARE(kwinScale, 1.5);
            const QSize fallbackSize = kdeFallbackRegionSize(spanning, kwinScale);
            QCOMPARE(fallbackSize, QSize(603, 453));
            const KdeRecordingGeometry gf = kdeEvenRecordingGeometry(fallbackSize, {});
            QCOMPARE(gf.streamSize, QSize(603, 453));
            QCOMPARE(gf.crop, QRect(0, 0, 602, 452));
            QCOMPARE(gf.canvas, QSize(602, 452));
            // v3/v4 spanning fallback uses wl_fixed-quantized kdeRegionKwinScale (e.g. 1.75 -> 448/256 = 1.75).
            const std::vector<KdeOutputInfo> outs175{
                {{0, 0, 1920, 1080}, {1920, 1080}, 1.0},
                {{1920, 0, 1097, 617}, {1920, 1080}, 1.75},
            };
            const QRect span175(1800, 100, 201, 151);
            QVERIFY(!planKdeRegionForOutputs(span175, outs175, false).has_value());
            const double scale175 = std::round(kdeRegionKwinScale(span175, outs175) * 256.0) / 256.0;
            QCOMPARE(scale175, 1.75);
            const KdeRecordingGeometry gf175 = kdeEvenRecordingGeometry(kdeFallbackRegionSize(span175, scale175), {});
            QCOMPARE(gf175.streamSize, QSize(352, 264));
            QVERIFY(gf175.crop.isEmpty());
            QCOMPARE(gf175.canvas, QSize(352, 264));
        }
        // 6. All scales and residue classes always yield even canvas >= 2 and crop inside stream.
        const QSize phys(1920, 1080);
        for (const int pct : {100, 125, 150, 175, 200}) {
            const double scale = double(pct) / 100.0;
            const QRect output(0, 0, kwinRound(phys.width() / scale), kwinRound(phys.height() / scale));
            const std::vector<KdeOutputInfo> outs{{output, phys, scale}};
            for (const QRect& r : {QRect(101, 81, 301, 203), QRect(100, 80, 100, 100),
                                   QRect(output.width() - 301, output.height() - 203, 301, 203), output}) {
                const auto sel = planKdeRegionForOutputs(r, outs, true);
                QVERIFY(sel.has_value());
                const KdeRecordingGeometry g = kdeEvenRecordingGeometry(sel->plan.streamSize, sel->plan.crop);
                QVERIFY(!g.canvas.isEmpty());
                QCOMPARE(g.canvas.width() % 2, 0);
                QCOMPARE(g.canvas.height() % 2, 0);
                if (g.crop.isValid()) {
                    QCOMPARE(g.crop.size(), g.canvas);
                    QVERIFY(QRect(QPoint(0, 0), g.streamSize).contains(g.crop));
                } else {
                    QCOMPARE(g.streamSize, g.canvas);
                }
            }
        }
        // 7. Degenerate < 2 px physical region returns empty canvas.
        QVERIFY(kdeEvenRecordingGeometry(QSize(1, 100), {}).canvas.isEmpty());
        QVERIFY(kdeEvenRecordingGeometry(QSize(100, 100), QRect(0, 0, 1, 10)).canvas.isEmpty());
    }

    void outputPhysicalSizeHandlesScaleRotationAndOddModes() {
        using putgd::record::KdeRecordingGeometry;
        using putgd::record::kdeEvenRecordingGeometry;
        using putgd::record::kdeOutputPhysicalSize;
        // Normal scaled monitor (125%–200%): physical size is the output's mode.
        const QSize p1080 = kdeOutputPhysicalSize(QSize(1920, 1080), false);
        QCOMPARE(p1080, QSize(1920, 1080));
        const KdeRecordingGeometry g1080 = kdeEvenRecordingGeometry(p1080, {});
        QCOMPARE(g1080.streamSize, QSize(1920, 1080));
        QVERIFY(g1080.crop.isEmpty());
        QCOMPARE(g1080.canvas, QSize(1920, 1080));
        // 4K 200% monitor.
        QCOMPARE(kdeOutputPhysicalSize(QSize(3840, 2160), false), QSize(3840, 2160));
        // 90/270 degree rotated output transposes the panel mode.
        const QSize prot = kdeOutputPhysicalSize(QSize(1920, 1080), true);
        QCOMPARE(prot, QSize(1080, 1920));
        QCOMPARE(kdeEvenRecordingGeometry(prot, {}).canvas, QSize(1080, 1920));
        // Odd physical mode trims 1 px to even canvas with explicit crop.
        const KdeRecordingGeometry godd = kdeEvenRecordingGeometry(kdeOutputPhysicalSize(QSize(1365, 768), false), {});
        QCOMPARE(godd.streamSize, QSize(1365, 768));
        QCOMPARE(godd.crop, QRect(0, 0, 1364, 768));
        QCOMPARE(godd.canvas, QSize(1364, 768));
        // Missing or degenerate mode returns empty size so callers fall back cleanly.
        QVERIFY(!kdeOutputPhysicalSize(QSize(), false).isValid());
        QVERIFY(!kdeOutputPhysicalSize(QSize(1, 1080), false).isValid());
    }

    // #3525: KDE window recordings use the hosting output's true fractional scale
    // rather than Qt's integer-ceiling QScreen::devicePixelRatio().
    void windowOutputScalePicksFractionalHostOutput() {
        using putgd::record::kdeOutputPhysicalSize;
        using putgd::record::kdeWindowOutputScale;
        // 1. Single output at 100%, 125%, 150%, 175%, 200% (including rotated 90 deg at 125%).
        for (const int pct : {100, 125, 150, 175, 200}) {
            const double s = double(pct) / 100.0;
            const QSize phys(1920, 1080);
            const QRect out(0, 0, kwinRound(phys.width() / s), kwinRound(phys.height() / s));
            const std::vector<KdeOutputInfo> outs{{out, phys, inferKdeOutputScale(phys, out.size(), false)}};
            QCOMPARE(kdeWindowOutputScale(QRect(10, 10, 600, 400), outs), s);
        }
        {
            const QSize mode(1920, 1080);
            const QSize phys = kdeOutputPhysicalSize(mode, true);
            const QRect out(0, 0, 864, 1536);
            const std::vector<KdeOutputInfo> outs{{out, phys, inferKdeOutputScale(mode, out.size(), true)}};
            QCOMPARE(kdeWindowOutputScale(QRect(20, 20, 800, 600), outs), 1.25);
        }
        // 2. Two side-by-side monitors (100% + 150%) and mirrored outputs (either order).
        {
            const std::vector<KdeOutputInfo> outs{
                {{0, 0, 1920, 1080}, {1920, 1080}, 1.0},
                {{1920, 0, 1280, 720}, {1920, 1080}, 1.5},
            };
            QCOMPARE(kdeWindowOutputScale(QRect(100, 100, 800, 600), outs), 1.0);
            QCOMPARE(kdeWindowOutputScale(QRect(2000, 50, 800, 600), outs), 1.5);
            // Center on left monitor even though right edge crosses onto 150% monitor.
            QCOMPARE(kdeWindowOutputScale(QRect(1200, 100, 1000, 500), outs), 1.0);
            // Center on right monitor.
            QCOMPARE(kdeWindowOutputScale(QRect(1700, 100, 1000, 500), outs), 1.5);
        }
        for (const bool lowFirst : {true, false}) {
            const KdeOutputInfo low{{0, 0, 1280, 720}, {1280, 720}, 1.0};
            const KdeOutputInfo high{{0, 0, 1280, 720}, {1920, 1080}, 1.5};
            const std::vector<KdeOutputInfo> outs = lowFirst ? std::vector<KdeOutputInfo>{low, high}
                                                             : std::vector<KdeOutputInfo>{high, low};
            QCOMPARE(kdeWindowOutputScale(QRect(50, 50, 600, 400), outs), 1.5);
        }
        // 3. Center falls in an L-shaped gap between monitors -> picks largest overlap area.
        {
            const std::vector<KdeOutputInfo> outs{
                {{0, 0, 1000, 1000}, {1000, 1000}, 1.0},
                {{1000, 500, 1000, 500}, {1500, 750}, 1.5},
            };
            // Window [900, 0, 1000, 700] has center (1399, 349) in the empty top-right quadrant.
            // Overlaps left monitor by 100x700 = 70,000 and right monitor by 900x200 = 180,000 -> picks 1.5.
            QCOMPARE(kdeWindowOutputScale(QRect(900, 0, 1000, 700), outs), 1.5);
        }
        // 4. Unreported mode, empty window rect, or offscreen window returns 0.0 (fallback to QScreen).
        {
            const std::vector<KdeOutputInfo> noMode{{{0, 0, 1536, 864}, QSize(), 1.0}};
            QCOMPARE(kdeWindowOutputScale(QRect(0, 0, 800, 600), noMode), 0.0);
            const std::vector<KdeOutputInfo> valid{{{0, 0, 1536, 864}, {1920, 1080}, 1.25}};
            QCOMPARE(kdeWindowOutputScale(QRect(), valid), 0.0);
            QCOMPARE(kdeWindowOutputScale(QRect(5000, 5000, 800, 600), valid), 0.0);
        }
    }

    // #3745: whole-monitor captures on KDE Plasma route through stream_region
    // whenever it yields exact, uncropped physical pixels without resampling or
    // scale mismatch, and fall back to throttled stream_output otherwise.
    void outputStreamPlanUsesRegionWhenExactAndFallsBackWhenNot() {
        using putgd::record::KdeOutputStreamPlan;
        using putgd::record::kdeOutputPhysicalSize;
        using putgd::record::planKdeOutputStream;

        // 1. Standard 1080p and 4K single outputs at 100%, 125%, 150%, 175%, 200% (plus rotated 90 deg).
        for (const QSize& mode : {QSize(1920, 1080), QSize(3840, 2160), QSize(1280, 800)}) {
            for (const bool turned : {false, true}) {
                const QSize phys = kdeOutputPhysicalSize(mode, turned);
                for (const int pct : {100, 125, 150, 175, 200}) {
                    if (mode == QSize(1280, 800) && pct == 175) continue;  // 731 * 1.75 = 1279.25 -> 1279 != 1280
                    const double scale = double(pct) / 100.0;
                    const QRect logical(0, 0, kwinRound(phys.width() / scale), kwinRound(phys.height() / scale));
                    const std::vector<KdeOutputInfo> outs{{logical, phys, inferKdeOutputScale(mode, logical.size(), turned)}};
                    const KdeOutputStreamPlan p = planKdeOutputStream(0, outs, true);
                    QVERIFY2(p.useRegion, qPrintable(QStringLiteral("%1x%2 turned=%3 %4%%").arg(mode.width()).arg(mode.height()).arg(turned).arg(pct)));
                    QCOMPARE(p.streamSize, phys);
                    QVERIFY(std::abs(p.scale - scale) < 1e-6);
                }
            }
        }

        // 2. Non-exact physical rounding falls back cleanly to stream_output instead of mismatching by 1 px.
        {
            // 2560x1440 @ 150% -> logical 1707x960 -> round(1707 * 1.5) = 2561 != 2560.
            const std::vector<KdeOutputInfo> outs1440{{{0, 0, 1707, 960}, {2560, 1440}, 1.5}};
            const KdeOutputStreamPlan p1440 = planKdeOutputStream(0, outs1440, true);
            QVERIFY(!p1440.useRegion);
            QCOMPARE(p1440.streamSize, QSize(2560, 1440));
            // 1366x768 @ 175% -> logical 781x439 -> round(781 * 1.75) = 1367 != 1366.
            const std::vector<KdeOutputInfo> outs1366{{{0, 0, 781, 439}, {1366, 768}, 1.75}};
            QVERIFY(!planKdeOutputStream(0, outs1366, true).useRegion);
        }

        // 3. Side-by-side monitors (different scales): second monitor uses stream_region when exact.
        {
            const std::vector<KdeOutputInfo> outs{
                {{0, 0, 1920, 1080}, {1920, 1080}, 1.0},
                {{1920, 0, 1280, 720}, {1920, 1080}, 1.5},
            };
            const KdeOutputStreamPlan p0 = planKdeOutputStream(0, outs, true);
            const KdeOutputStreamPlan p1 = planKdeOutputStream(1, outs, true);
            QVERIFY(p0.useRegion);
            QCOMPARE(p0.streamSize, QSize(1920, 1080));
            QVERIFY(p1.useRegion);
            QCOMPARE(p1.streamSize, QSize(1920, 1080));
            QCOMPARE(p1.scale, 1.5);
        }

        // 4. Mirrored outputs: identical-scale mirrors use stream_region; mixed-scale mirror falls back on the lower-scale output.
        {
            const std::vector<KdeOutputInfo> sameScale{
                {{0, 0, 1920, 1080}, {1920, 1080}, 1.0},
                {{0, 0, 1920, 1080}, {1920, 1080}, 1.0},
            };
            QVERIFY(planKdeOutputStream(0, sameScale, true).useRegion);
            QVERIFY(planKdeOutputStream(1, sameScale, true).useRegion);

            const std::vector<KdeOutputInfo> mixedMirror{
                {{0, 0, 1280, 720}, {1280, 720}, 1.0},
                {{0, 0, 1280, 720}, {1920, 1080}, 1.5},
            };
            QVERIFY(!planKdeOutputStream(0, mixedMirror, true).useRegion);  // KWin v5 would render 1.5x
            QVERIFY(planKdeOutputStream(1, mixedMirror, true).useRegion);   // 1.5x matches max intersecting scale
        }

        // 5. Sub-100% scale: falls back on v5+ (KWin clamps to 1.0), allowed on v3/v4 (explicit scale).
        {
            const std::vector<KdeOutputInfo> subUnit{{{0, 0, 2560, 1440}, {1920, 1080}, 0.75}};
            QVERIFY(!planKdeOutputStream(0, subUnit, true).useRegion);
            QVERIFY(planKdeOutputStream(0, subUnit, false).useRegion);
        }

        // 6. Odd negative origin that would resample falls back; unreported mode falls back.
        {
            const std::vector<KdeOutputInfo> negOdd{{{-1097, 0, 1280, 720}, {1920, 1080}, 1.5}};
            QVERIFY(!planKdeOutputStream(0, negOdd, true).useRegion);

            const std::vector<KdeOutputInfo> noMode{{{0, 0, 1920, 1080}, QSize(), 1.0}};
            const KdeOutputStreamPlan p = planKdeOutputStream(0, noMode, true);
            QVERIFY(!p.useRegion);
            QVERIFY(!p.streamSize.isValid());
        }
    }
};

QTEST_GUILESS_MAIN(KdeRegionPlanTest)
#include "test_kde_region_plan.moc"
