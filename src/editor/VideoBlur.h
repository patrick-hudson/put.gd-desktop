#pragma once
#include <QImage>
#include <algorithm>
#include <vector>

namespace putgd::editor {
// The video review and the settings sample use the same two-pass filter.
inline void videoBlur(QImage& image, const QRect& rect, int radius) {
    // Two passes of a separable box filter inside rect, as the export applies avgblur twice.
    // Prefix sums make each output pixel one subtraction per channel, so the
    // cost no longer grows with the radius; only the rect is copied.
    const int w = rect.width(), h = rect.height();
    if (w < 1 || h < 1) return;
    std::vector<int> sumR(size_t(std::max(w, h)) + 1), sumG(sumR.size()), sumB(sumR.size());
    auto average = [&](int count, int lo, int hi, QRgb* out) {
        // [lo, hi] clamped to the line, like the clamped window of the direct filter.
        for (int i = 0; i < count; ++i) {
            const int a = std::max(0, i - radius), b = std::min(count - 1, i + radius), n = b - a + 1;
            out[i] = qRgb((sumR[b + 1] - sumR[a]) / n, (sumG[b + 1] - sumG[a]) / n, (sumB[b + 1] - sumB[a]) / n);
        }
        Q_UNUSED(lo); Q_UNUSED(hi);
    };
    std::vector<QRgb> line(size_t(std::max(w, h)));
    for (int pass = 0; pass < 2; ++pass) {
        for (int y = rect.top(); y <= rect.bottom(); ++y) {
            auto* row = reinterpret_cast<QRgb*>(image.scanLine(y)) + rect.left();
            sumR[0] = sumG[0] = sumB[0] = 0;
            for (int x = 0; x < w; ++x) { sumR[x + 1] = sumR[x] + qRed(row[x]); sumG[x + 1] = sumG[x] + qGreen(row[x]); sumB[x + 1] = sumB[x] + qBlue(row[x]); }
            average(w, 0, w - 1, row);
        }
        for (int x = rect.left(); x <= rect.right(); ++x) {
            sumR[0] = sumG[0] = sumB[0] = 0;
            for (int y = 0; y < h; ++y) { const QRgb p = reinterpret_cast<const QRgb*>(image.constScanLine(rect.top() + y))[x]; sumR[y + 1] = sumR[y] + qRed(p); sumG[y + 1] = sumG[y] + qGreen(p); sumB[y + 1] = sumB[y] + qBlue(p); }
            average(h, 0, h - 1, line.data());
            for (int y = 0; y < h; ++y) reinterpret_cast<QRgb*>(image.scanLine(rect.top() + y))[x] = line[size_t(y)];
        }
    }
}
}
