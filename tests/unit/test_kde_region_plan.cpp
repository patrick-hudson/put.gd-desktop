#include "record/KdeRegionPlan.h"
#include <QTest>
#include <algorithm>
#include <cmath>

using putgd::record::KdeRegionPlan;
using putgd::record::inferKdeOutputScale;
using putgd::record::planKdeRegion;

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
};

QTEST_GUILESS_MAIN(KdeRegionPlanTest)
#include "test_kde_region_plan.moc"
